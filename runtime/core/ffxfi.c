/**
 * @file ffxfi.c
 * @brief AMD FidelityFX Frame Interpolation and Optical Flow (FSR 3.1.4, MIT; provenance in runtime/third_party/ffxfi)
 * on the runtime's Vulkan calls (ffxfi.h): the dispatch logic of ffx_frameinterpolation.cpp and ffx_opticalflow.cpp,
 * with ffx_fsr3.cpp's glue between them (optical flow on the HUD-less colour, its 8 px blocks, the scale of one over
 * the display size). The passes are FidelityFX's GLSL with the two changes in NOTICE, compiled into ffxfi_data.h and
 * ffxof_data.h.
 *
 * What differs: the maximum render size is the display size, the depth is never infinite, there is no debug view,
 * no distortion field (the default one-pixel zero field), no async compute and no frame ID check (a reset starts
 * over instead), and every barrier between passes is a full compute barrier.
 */
#include "ffxfi.h"

#include "core.h"
#include "ffx.h"
#include "ffxfi_data.h"
#include "ffxof_data.h"
#include "post_data.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SUBGROUP_ARITHMETIC 0x4u
#define FRAMES 8u
#define SETS_PER_FRAME 48u
#define SETS (FRAMES * SETS_PER_FRAME)
#define OF_LEVELS 7u
#define OF_INPUT_LEVELS 7u
#define OF_BLOCK 8u
#define SCD_BINS (256u * 9u)
#define PYRAMID_VIEWS 12u
#define CB_SLOT 256u
#define CB_FI 0u
#define CB_PYR_GAME 1u
#define CB_PYR 2u
#define CB_OF 3u
#define CB_SLOTS (CB_OF + OF_LEVELS)

/** @brief The interpolator's own images (ffx_frameinterpolation.cpp's and ffx_opticalflow.cpp's surfaces). */
enum {
    R_DILATED_MOTION_VECTORS,
    R_DILATED_DEPTH,
    R_RECONSTRUCTED_DEPTH_PREVIOUS_FRAME,
    R_RECONSTRUCTED_DEPTH_INTERPOLATED_FRAME,
    R_GAME_MV_X,
    R_GAME_MV_Y,
    R_OF_MV_X,
    R_OF_MV_Y,
    R_DISOCCLUSION_MASK,
    R_INPAINTING_PYRAMID,
    R_DEFAULT_DISTORTION_FIELD,
    R_OF_VECTOR,
    R_OF_SCD_OUTPUT,
    R_OF_SCD_HISTOGRAM,
    R_OF_SCD_PREVIOUS_HISTOGRAM,
    R_OF_SCD_TEMP,
    R_OF_INPUT_1,
    R_OF_INPUT_2 = R_OF_INPUT_1 + OF_INPUT_LEVELS,
    R_OF_FLOW_1 = R_OF_INPUT_2 + OF_INPUT_LEVELS,
    R_OF_FLOW_2 = R_OF_FLOW_1 + OF_LEVELS,
    R_COUNT = R_OF_FLOW_2 + OF_LEVELS
};

/** @brief What a shader resource name binds; the per-pass choice of ping-pong images is in the bind table. */
enum {
    N_UNKNOWN,
    N_SAMPLER,
    N_INPUT_MOTION,
    N_INPUT_DEPTH,
    N_INPUT_COLOR,
    N_PREVIOUS_SOURCE,
    N_CURRENT_SOURCE,
    N_PRESENT,
    N_OUTPUT,
    N_COUNTERS,
    N_CB_FI,
    N_CB_PYRAMID,
    N_CB_OF,
    N_PYRAMID_MIP,
    N_OF_INPUT,
    N_OF_INPUT_LEVEL,
    N_OF_PREVIOUS_INPUT,
    N_OF_FLOW,
    N_OF_FLOW_PREVIOUS,
    N_OF_FLOW_NEXT,
    N_FIXED
};

static const struct {
    const char *name;
    uint8_t what, image;
} g_names[] = {
    { "s_LinearClamp", N_SAMPLER, 0 },
    { "r_input_motion_vectors", N_INPUT_MOTION, 0 },
    { "r_input_depth", N_INPUT_DEPTH, 0 },
    { "r_input_color", N_INPUT_COLOR, 0 },
    { "r_previous_interpolation_source", N_PREVIOUS_SOURCE, 0 },
    { "r_current_interpolation_source", N_CURRENT_SOURCE, 0 },
    { "r_present_backbuffer", N_PRESENT, 0 },
    { "rw_output", N_OUTPUT, 0 },
    { "r_output", N_OUTPUT, 0 },
    { "rw_counters", N_COUNTERS, 0 },
    { "r_counters", N_COUNTERS, 0 },
    { "cbFI", N_CB_FI, 0 },
    { "cbInpaintingPyramid", N_CB_PYRAMID, 0 },
    { "cbOF", N_CB_OF, 0 },
    { "rw_reconstructed_depth_previous_frame", N_FIXED, R_RECONSTRUCTED_DEPTH_PREVIOUS_FRAME },
    { "r_reconstructed_depth_previous_frame", N_FIXED, R_RECONSTRUCTED_DEPTH_PREVIOUS_FRAME },
    { "rw_reconstructed_depth_interpolated_frame", N_FIXED, R_RECONSTRUCTED_DEPTH_INTERPOLATED_FRAME },
    { "r_reconstructed_depth_interpolated_frame", N_FIXED, R_RECONSTRUCTED_DEPTH_INTERPOLATED_FRAME },
    { "rw_dilated_motion_vectors", N_FIXED, R_DILATED_MOTION_VECTORS },
    { "r_dilated_motion_vectors", N_FIXED, R_DILATED_MOTION_VECTORS },
    { "rw_dilated_depth", N_FIXED, R_DILATED_DEPTH },
    { "r_dilated_depth", N_FIXED, R_DILATED_DEPTH },
    { "rw_game_motion_vector_field_x", N_FIXED, R_GAME_MV_X },
    { "r_game_motion_vector_field_x", N_FIXED, R_GAME_MV_X },
    { "rw_game_motion_vector_field_y", N_FIXED, R_GAME_MV_Y },
    { "r_game_motion_vector_field_y", N_FIXED, R_GAME_MV_Y },
    { "rw_optical_flow_motion_vector_field_x", N_FIXED, R_OF_MV_X },
    { "r_optical_flow_motion_vector_field_x", N_FIXED, R_OF_MV_X },
    { "rw_optical_flow_motion_vector_field_y", N_FIXED, R_OF_MV_Y },
    { "r_optical_flow_motion_vector_field_y", N_FIXED, R_OF_MV_Y },
    { "rw_disocclusion_mask", N_FIXED, R_DISOCCLUSION_MASK },
    { "r_disocclusion_mask", N_FIXED, R_DISOCCLUSION_MASK },
    { "r_inpainting_pyramid", N_FIXED, R_INPAINTING_PYRAMID },
    { "r_input_distortion_field", N_FIXED, R_DEFAULT_DISTORTION_FIELD },
    { "r_optical_flow", N_OF_FLOW, 0 },
    { "r_optical_flow_scd", N_FIXED, R_OF_SCD_OUTPUT },
    { "rw_optical_flow_scd_output", N_FIXED, R_OF_SCD_OUTPUT },
    { "rw_optical_flow_scd_histogram", N_FIXED, R_OF_SCD_HISTOGRAM },
    { "rw_optical_flow_scd_previous_histogram", N_FIXED, R_OF_SCD_PREVIOUS_HISTOGRAM },
    { "rw_optical_flow_scd_temp", N_FIXED, R_OF_SCD_TEMP },
    { "rw_optical_flow_input", N_OF_INPUT, 0 },
    { "r_optical_flow_input", N_OF_INPUT, 0 },
    { "r_optical_flow_previous_input", N_OF_PREVIOUS_INPUT, 0 },
    { "rw_optical_flow", N_OF_FLOW, 0 },
    { "r_optical_flow_previous", N_OF_FLOW_PREVIOUS, 0 },
    { "rw_optical_flow_next_level", N_OF_FLOW_NEXT, 0 },
};

/** @brief cbFI (FrameInterpolationConstants), std140. */
typedef struct cb_fi {
    int32_t render_size[2], display_size[2];
    float display_size_rcp[2], camera_near, camera_far;
    int32_t upscaler_target_size[2], mode, reset;
    float device_to_view_depth[4];
    float delta_time;
    int32_t hudless_attached, distortion_field_size[2];
    float optical_flow_scale[2];
    int32_t optical_flow_block_size;
    uint32_t dispatch_flags;
    int32_t max_render_size[2], optical_flow_half_res_mode, num_instances;
    int32_t interpolation_rect_base[2], interpolation_rect_size[2];
    float debug_bar_color[3];
    uint32_t back_buffer_transfer_function;
    float min_max_luminance[2], tan_half_fov, pad1;
    float jitter[2], motion_vector_scale[2];
} cb_fi;

/** @brief cbInpaintingPyramid. */
typedef struct cb_pyramid {
    uint32_t mips, num_work_groups, work_group_offset[2];
} cb_pyramid;

/** @brief cbOF (OpticalflowConstants), std140. */
typedef struct cb_of {
    int32_t input_luma_resolution[2];
    uint32_t pyramid_level, pyramid_level_count;
    uint32_t frame_index, back_buffer_transfer_function;
    float min_max_luminance[2];
} cb_of;

/** @brief One pass's bindings that change from dispatch to dispatch. */
typedef struct pass_binds {
    uint32_t cb_slot;
    uint32_t of_input, of_input_level, of_previous_input, of_flow, of_flow_previous, of_flow_next;
} pass_binds;

struct rl_ffxfi {
    rl_ffx_vk vk;
    rlvk_handle sampler, pool, cb, cb_memory, counters, counters_memory;
    uint8_t fi_what[RL_FFXFI_NAMES], fi_image[RL_FFXFI_NAMES];
    uint8_t of_what[RL_FFXOF_NAMES], of_image[RL_FFXOF_NAMES];
    rl_ffx_pipeline fi_modules[RL_FFXFI_MODULES], of_modules[RL_FFXOF_MODULES];
    rl_ffx_pipeline gate_sum, gate_apply;
    rl_ffx_image images[R_COUNT];
    rlvk_handle pyramid_views[PYRAMID_VIEWS];
    rl_ffx_image previous;
    int32_t previous_format;
    uint32_t display[2], render[2], pyramid_mips, of_size[OF_LEVELS][2];
    uint32_t options, used, of_frame;
    uint64_t dispatches;
    bool sized, fresh, prepared, flow;
    cb_fi c;
    cb_of o;
    const rl_ffxfi_prepare_in *prep;
    const rl_ffxfi_frame_in *frame;
    /** @brief The debug dump (RELIFT_UPSCALER_DUMP), or NULL. */
    rl_ffx_dump *dump;
};

static void drop_images(rl_ffxfi *f)
{
    for (uint32_t i = 0; i < PYRAMID_VIEWS; i++)
        if (f->pyramid_views[i])
            f->vk.vkDestroyImageView(f->vk.device, f->pyramid_views[i], NULL), f->pyramid_views[i] = 0;
    for (uint32_t i = 0; i < R_COUNT; i++)
        rl_ffx_image_free(&f->vk, &f->images[i]);
    rl_ffx_image_free(&f->vk, &f->previous);
    f->sized = false;
}

void rl_ffxfi_free(rl_ffxfi *f)
{
    if (!f)
        return;
    if (f->vk.vkDestroyImageView) {
        rl_ffx_dump_free(f->dump, &f->vk);
        drop_images(f);
        for (uint32_t m = 0; m < RL_FFXFI_MODULES; m++)
            rl_ffx_pipeline_free(&f->vk, &f->fi_modules[m]);
        for (uint32_t m = 0; m < RL_FFXOF_MODULES; m++)
            rl_ffx_pipeline_free(&f->vk, &f->of_modules[m]);
        rl_ffx_pipeline_free(&f->vk, &f->gate_sum);
        rl_ffx_pipeline_free(&f->vk, &f->gate_apply);
        if (f->cb)
            f->vk.vkDestroyBuffer(f->vk.device, f->cb, NULL);
        if (f->cb_memory)
            f->vk.vkFreeMemory(f->vk.device, f->cb_memory, NULL);
        if (f->counters)
            f->vk.vkDestroyBuffer(f->vk.device, f->counters, NULL);
        if (f->counters_memory)
            f->vk.vkFreeMemory(f->vk.device, f->counters_memory, NULL);
        if (f->pool)
            f->vk.vkDestroyDescriptorPool(f->vk.device, f->pool, NULL);
        if (f->sampler)
            f->vk.vkDestroySampler(f->vk.device, f->sampler, NULL);
    }
    free(f);
}

static rl_ffxfi *failed(rl_ffxfi *f, const char *what)
{
    rl_log(RL_LOG_WARN, "framegen", "FidelityFX frame interpolation did not start: %s", what);
    rl_ffxfi_free(f);
    return NULL;
}

/** @brief Fills what and image for each of n shader names from g_names; false when one is not known. */
static bool map_names(const char *const *names, uint32_t n, uint8_t *what, uint8_t *image)
{
    for (uint32_t i = 0; i < n; i++) {
        what[i] = N_UNKNOWN;
        for (size_t k = 0; k < sizeof g_names / sizeof g_names[0]; k++)
            if (!strcmp(names[i], g_names[k].name)) {
                what[i] = g_names[k].what;
                image[i] = g_names[k].image;
            }
        if (!strncmp(names[i], "rw_inpainting_pyramid", 21)) {
            what[i] = N_PYRAMID_MIP;
            image[i] = (uint8_t)atoi(names[i] + 21);
        } else if (!strncmp(names[i], "rw_optical_flow_input_level_", 28)) {
            what[i] = N_OF_INPUT_LEVEL;
            image[i] = (uint8_t)atoi(names[i] + 28);
        }
        if (what[i] == N_UNKNOWN) {
            rl_log(RL_LOG_WARN, "framegen", "FidelityFX frame interpolation reads %s, which relift does not bind",
                   names[i]);
            return false;
        }
    }
    return true;
}

static bool buffer_new(rl_ffxfi *f, uint32_t size, uint32_t usage, rlvk_handle *buf, rlvk_handle *mem)
{
    rlvk_buffer_create_info bi = { .sType = RLVK_ST_BUFFER_CREATE_INFO, .size = size, .usage = usage };
    if (f->vk.vkCreateBuffer(f->vk.device, &bi, NULL, buf) != RLVK_SUCCESS)
        return false;
    rlvk_memory_requirements req;
    f->vk.vkGetBufferMemoryRequirements(f->vk.device, *buf, &req);
    return rl_ffx_bind_memory(&f->vk, &req, mem) && f->vk.vkBindBufferMemory(f->vk.device, *buf, *mem, 0) == 0;
}

rl_ffxfi *rl_ffxfi_new(const rl_post_device *d)
{
    if (!d || !d->device || !d->get_device_proc_addr)
        return NULL;
    if (!rl_ffx_has_quads(d)) {
        rl_log(RL_LOG_WARN, "framegen", "FidelityFX frame interpolation needs quad subgroup operations in compute");
        return NULL;
    }
    rl_ffxfi *f = calloc(1, sizeof *f);
    if (!f)
        return NULL;
    uint32_t ops = 0, wave = rl_ffx_subgroup_size(d, &ops);
    f->flow = (wave == 32 || wave == 64) && (ops & SUBGROUP_ARITHMETIC);
    if (!f->flow)
        rl_log(RL_LOG_INFO, "framegen",
               "FidelityFX optical flow needs 32 or 64 wide subgroups with arithmetic (this device: %u wide); frames "
               "are made from the game's motion alone",
               wave);
    if (!rl_ffx_vk_load(&f->vk, d, "FidelityFX frame interpolation"))
        return failed(f, "a device function is missing");
    if (!map_names(rl_ffxfi_names, RL_FFXFI_NAMES, f->fi_what, f->fi_image) ||
        !map_names(rl_ffxof_names, RL_FFXOF_NAMES, f->of_what, f->of_image))
        return failed(f, "a pass reads an unknown resource");
    rlvk_sampler_create_info si = {
        .sType = RLVK_ST_SAMPLER_CREATE_INFO,
        .magFilter = RLVK_FILTER_LINEAR,
        .minFilter = RLVK_FILTER_LINEAR,
        .mipmapMode = RLVK_SAMPLER_MIPMAP_MODE_LINEAR,
        .addressModeU = RLVK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = RLVK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = RLVK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .maxAnisotropy = 1.0f,
        .maxLod = 1000.0f,
    };
    if (f->vk.vkCreateSampler(f->vk.device, &si, NULL, &f->sampler) != RLVK_SUCCESS)
        return failed(f, "vkCreateSampler failed");
    rlvk_descriptor_pool_size ps[5] = {
        { RLVK_DESCRIPTOR_TYPE_SAMPLER, SETS },
        { RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, SETS * 8 },
        { RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, SETS * 14 },
        { RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, SETS * 2 },
        { RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, SETS },
    };
    rlvk_descriptor_pool_create_info dp = {
        .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = SETS, .poolSizeCount = 5, .pPoolSizes = ps
    };
    if (f->vk.vkCreateDescriptorPool(f->vk.device, &dp, NULL, &f->pool) != RLVK_SUCCESS)
        return failed(f, "vkCreateDescriptorPool failed");
    if (!buffer_new(f, CB_SLOTS * CB_SLOT, RLVK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | RLVK_BUFFER_USAGE_TRANSFER_DST_BIT,
                    &f->cb, &f->cb_memory) ||
        !buffer_new(f, 24, RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT | RLVK_BUFFER_USAGE_TRANSFER_DST_BIT, &f->counters,
                    &f->counters_memory))
        return failed(f, "its buffers could not be made");
    f->dump = rl_ffx_dump_new("ffxfi");
    return f;
}

/** @brief The size of image i for display w by h (render images are display-sized: the maximum render size). */
static void image_size(const rl_ffxfi *f, uint32_t i, uint32_t w, uint32_t h, uint32_t *iw, uint32_t *ih)
{
    *iw = w, *ih = h;
    if (i == R_INPAINTING_PYRAMID)
        *iw = w / 2, *ih = h / 2;
    else if (i == R_DEFAULT_DISTORTION_FIELD || i == R_OF_SCD_OUTPUT || i == R_OF_SCD_TEMP)
        *iw = i == R_DEFAULT_DISTORTION_FIELD ? 1 : 3, *ih = 1;
    else if (i == R_OF_SCD_HISTOGRAM || i == R_OF_SCD_PREVIOUS_HISTOGRAM)
        *iw = SCD_BINS, *ih = 1;
    else if (i == R_OF_VECTOR)
        *iw = f->of_size[0][0], *ih = f->of_size[0][1];
    else if (i >= R_OF_INPUT_1 && i < R_OF_FLOW_1)
        *iw = w >> ((i - R_OF_INPUT_1) % OF_INPUT_LEVELS), *ih = h >> ((i - R_OF_INPUT_1) % OF_INPUT_LEVELS);
    else if (i >= R_OF_FLOW_1 && i < R_COUNT)
        *iw = f->of_size[(i - R_OF_FLOW_1) % OF_LEVELS][0], *ih = f->of_size[(i - R_OF_FLOW_1) % OF_LEVELS][1];
    *iw = *iw ? *iw : 1;
    *ih = *ih ? *ih : 1;
}

static int32_t image_format(uint32_t i)
{
    switch (i) {
    case R_DILATED_MOTION_VECTORS:
        return RLVK_FORMAT_R16G16_SFLOAT;
    case R_DILATED_DEPTH:
    case R_OF_SCD_PREVIOUS_HISTOGRAM:
        return RLVK_FORMAT_R32_SFLOAT;
    case R_DISOCCLUSION_MASK:
    case R_DEFAULT_DISTORTION_FIELD:
        return RLVK_FORMAT_R8G8_UNORM;
    case R_INPAINTING_PYRAMID:
        return RLVK_FORMAT_R16G16B16A16_SFLOAT;
    case R_OF_VECTOR:
        return RLVK_FORMAT_R16G16_SINT;
    default:
        if (i >= R_OF_INPUT_1 && i < R_OF_FLOW_1)
            return RLVK_FORMAT_R8_UINT;
        if (i >= R_OF_FLOW_1 && i < R_COUNT)
            return RLVK_FORMAT_R16G16_SINT;
        return RLVK_FORMAT_R32_UINT;
    }
}

/** @brief The FidelityFX resource name of each image (for the debug dump). */
static const char *image_name(uint32_t i)
{
    static const char *const names[] = {
        [R_DILATED_MOTION_VECTORS] = "dilated_motion_vectors",
        [R_DILATED_DEPTH] = "dilated_depth",
        [R_RECONSTRUCTED_DEPTH_PREVIOUS_FRAME] = "reconstructed_depth_previous_frame",
        [R_RECONSTRUCTED_DEPTH_INTERPOLATED_FRAME] = "reconstructed_depth_interpolated_frame",
        [R_GAME_MV_X] = "game_motion_vector_field_x",
        [R_GAME_MV_Y] = "game_motion_vector_field_y",
        [R_OF_MV_X] = "optical_flow_motion_vector_field_x",
        [R_OF_MV_Y] = "optical_flow_motion_vector_field_y",
        [R_DISOCCLUSION_MASK] = "disocclusion_mask",
        [R_INPAINTING_PYRAMID] = "inpainting_pyramid",
        [R_DEFAULT_DISTORTION_FIELD] = "default_distortion_field",
        [R_OF_VECTOR] = "optical_flow_vector",
        [R_OF_SCD_OUTPUT] = "optical_flow_scd_output",
        [R_OF_SCD_HISTOGRAM] = "optical_flow_scd_histogram",
        [R_OF_SCD_PREVIOUS_HISTOGRAM] = "optical_flow_scd_previous_histogram",
        [R_OF_SCD_TEMP] = "optical_flow_scd_temp",
    };
    static const char *const levels[] = { "0", "1", "2", "3", "4", "5", "6" };
    static char level_names[R_COUNT - R_OF_INPUT_1][40];
    if (i < sizeof names / sizeof names[0])
        return names[i];
    if (i >= R_COUNT)
        return NULL;
    char *n = level_names[i - R_OF_INPUT_1];
    if (!n[0]) {
        uint32_t k = i - R_OF_INPUT_1, kind = k / OF_INPUT_LEVELS;
        const char *what[] = { "optical_flow_input_1_level_", "optical_flow_input_2_level_", "optical_flow_1_level_",
                               "optical_flow_2_level_" };
        strcpy(n, what[kind]);
        strcat(n, levels[k % OF_INPUT_LEVELS]);
    }
    return n;
}

/** @brief Records the debug dump of f's named images for this dispatch. */
static void dump(rl_ffxfi *f, uint64_t cmd)
{
    if (!f->dump)
        return;
    rl_ffx_dump_image im[R_COUNT + 3];
    uint32_t n = 0;
    /* The frame's own images where the caller named them (general layout), first: what FidelityFX took and made; the dump keeps 32 images. */
    const rl_ffxfi_frame_in *fr = f->frame;
    const rl_upscale_image *own[3] = { &fr->color, &fr->hudless, &fr->out };
    static const char *const own_name[3] = { "present", "hudless", "output" };
    for (uint32_t k = 0; k < 3; k++)
        if (own[k]->image && own[k]->width == f->display[0] && own[k]->height == f->display[1])
            im[n++] = (rl_ffx_dump_image){ own_name[k], own[k]->image, own[k]->format, f->display[0], f->display[1],
                                           false };
    for (uint32_t i = 0; i < R_COUNT; i++) {
        if (!image_name(i))
            continue;
        uint32_t iw, ih;
        image_size(f, i, f->display[0], f->display[1], &iw, &ih);
        im[n++] = (rl_ffx_dump_image){ image_name(i), f->images[i].image, image_format(i), iw, ih, false };
    }
    rl_ffx_dump_record(f->dump, &f->vk, cmd, im, n, f->render, &f->c, sizeof f->c);
}

static bool make_images(rl_ffxfi *f, uint32_t w, uint32_t h)
{
    drop_images(f);
    f->display[0] = w, f->display[1] = h;
    f->of_size[0][0] = (w + OF_BLOCK - 1) / OF_BLOCK;
    f->of_size[0][1] = (h + OF_BLOCK - 1) / OF_BLOCK;
    for (uint32_t l = 1; l < OF_LEVELS; l++) {
        f->of_size[l][0] = (f->of_size[l - 1][0] + 1) / 2;
        f->of_size[l][1] = (f->of_size[l - 1][1] + 1) / 2;
    }
    uint32_t hw = w / 2 ? w / 2 : 1, hh = h / 2 ? h / 2 : 1, big = hw > hh ? hw : hh;
    f->pyramid_mips = 1;
    while (big >> f->pyramid_mips)
        f->pyramid_mips++;
    for (uint32_t i = 0; i < R_COUNT; i++) {
        uint32_t iw, ih;
        image_size(f, i, w, h, &iw, &ih);
        uint32_t mips = i == R_INPAINTING_PYRAMID ? f->pyramid_mips : 1;
        if (!rl_ffx_image_new(&f->vk, image_format(i), iw, ih, mips, &f->images[i]))
            return false;
    }
    for (uint32_t i = 0; i < PYRAMID_VIEWS; i++) {
        uint32_t level = i < f->pyramid_mips ? i : f->pyramid_mips - 1;
        f->pyramid_views[i] = rl_ffx_view(&f->vk, f->images[R_INPAINTING_PYRAMID].image,
                                          RLVK_FORMAT_R16G16B16A16_SFLOAT, level, 1);
        if (!f->pyramid_views[i])
            return false;
    }
    f->sized = true;
    f->fresh = true;
    f->dispatches = 0;
    return true;
}

/** @brief Makes the sampled-only image the previous colour is copied into (the frame's own format). */
static bool make_previous(rl_ffxfi *f, int32_t format)
{
    rl_ffx_image_free(&f->vk, &f->previous);
    rlvk_image_create_info ci = {
        .sType = RLVK_ST_IMAGE_CREATE_INFO,
        .imageType = RLVK_IMAGE_TYPE_2D,
        .format = format,
        .extent = { f->display[0], f->display[1], 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = RLVK_SAMPLE_COUNT_1_BIT,
        .tiling = RLVK_IMAGE_TILING_OPTIMAL,
        .usage = RLVK_IMAGE_USAGE_SAMPLED_BIT | RLVK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .initialLayout = RLVK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (f->vk.vkCreateImage(f->vk.device, &ci, NULL, &f->previous.image) != RLVK_SUCCESS)
        return false;
    rlvk_memory_requirements req;
    f->vk.vkGetImageMemoryRequirements(f->vk.device, f->previous.image, &req);
    if (!rl_ffx_bind_memory(&f->vk, &req, &f->previous.memory) ||
        f->vk.vkBindImageMemory(f->vk.device, f->previous.image, f->previous.memory, 0) != RLVK_SUCCESS ||
        !(f->previous.view = rl_ffx_view(&f->vk, f->previous.image, format, 0, 1)))
        return false;
    f->previous_format = format;
    f->fresh = true;
    return true;
}

/** @brief Moves every image of f to the general layout and clears it (after making them). */
static void first_use(rl_ffxfi *f, uint64_t cmd)
{
    const uint32_t all = RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | RLVK_PIPELINE_STAGE_TRANSFER_BIT;
    rlvk_image_memory_barrier ib[R_COUNT + 1];
    uint32_t n = 0;
    for (uint32_t i = 0; i <= R_COUNT; i++) {
        rlvk_handle im = i < R_COUNT ? f->images[i].image : f->previous.image;
        if (!im)
            continue;
        ib[n++] = (rlvk_image_memory_barrier){ .sType = RLVK_ST_IMAGE_MEMORY_BARRIER,
                                               .dstAccessMask = RLVK_ACCESS_TRANSFER_WRITE_BIT |
                                                                RLVK_ACCESS_SHADER_READ_BIT |
                                                                RLVK_ACCESS_SHADER_WRITE_BIT,
                                               .oldLayout = RLVK_IMAGE_LAYOUT_UNDEFINED,
                                               .newLayout = RLVK_IMAGE_LAYOUT_GENERAL,
                                               .srcQueueFamilyIndex = (uint32_t)RLVK_QUEUE_FAMILY_IGNORED,
                                               .dstQueueFamilyIndex = (uint32_t)RLVK_QUEUE_FAMILY_IGNORED,
                                               .image = im,
                                               .subresourceRange = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, ~0u, 0, 1 } };
    }
    f->vk.vkCmdPipelineBarrier(cmd, all, all, 0, 0, NULL, 0, NULL, n, ib);
    for (uint32_t i = 0; i < R_COUNT; i++)
        rl_ffx_clear(&f->vk, cmd, f->images[i].image, 0.0f, 0.0f);
    if (f->previous.image)
        rl_ffx_clear(&f->vk, cmd, f->previous.image, 0.0f, 0.0f);
    f->fresh = false;
}

static void full_barrier(const rl_ffxfi *f, uint64_t cmd)
{
    const uint32_t all = RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | RLVK_PIPELINE_STAGE_TRANSFER_BIT;
    const uint32_t access = RLVK_ACCESS_SHADER_READ_BIT | RLVK_ACCESS_SHADER_WRITE_BIT | RLVK_ACCESS_TRANSFER_READ_BIT |
                            RLVK_ACCESS_TRANSFER_WRITE_BIT | RLVK_ACCESS_UNIFORM_READ_BIT;
    rl_ffx_barrier(&f->vk, cmd, all, access, all, access);
}

/** @brief The view name n of a module binds in this dispatch (pb: the pass's changing bindings), or 0. */
static rlvk_handle view_of(const rl_ffxfi *f, uint8_t what, uint8_t image, const pass_binds *pb)
{
    const rl_ffxfi_frame_in *fr = f->frame;
    bool hudless = fr && fr->hudless.handle;
    switch (what) {
    case N_INPUT_MOTION:
        return f->prep ? f->prep->motion.handle : 0;
    case N_INPUT_DEPTH:
        return f->prep ? f->prep->depth.handle : 0;
    case N_INPUT_COLOR:
    case N_CURRENT_SOURCE:
        return fr ? (hudless ? fr->hudless.handle : fr->color.handle) : 0;
    case N_PRESENT:
        return fr ? (fr->ui ? fr->ui : fr->color.handle) : 0;
    case N_PREVIOUS_SOURCE:
        return fr && fr->previous.handle ? fr->previous.handle : f->previous.view;
    case N_OUTPUT:
        return fr ? fr->out.handle : 0;
    case N_PYRAMID_MIP:
        return f->pyramid_views[image < PYRAMID_VIEWS ? image : PYRAMID_VIEWS - 1];
    case N_OF_INPUT:
        return f->images[pb->of_input].view;
    case N_OF_INPUT_LEVEL:
        return f->images[pb->of_input_level + image].view;
    case N_OF_PREVIOUS_INPUT:
        return f->images[pb->of_previous_input].view;
    case N_OF_FLOW:
        return f->images[pb->of_flow].view;
    case N_OF_FLOW_PREVIOUS:
        return f->images[pb->of_flow_previous].view;
    case N_OF_FLOW_NEXT:
        return f->images[pb->of_flow_next].view;
    case N_FIXED:
        return f->images[image].view;
    default:
        return 0;
    }
}

/** @brief Bind and record one compute pass, including the barrier for its consumers. */
static bool dispatch(rl_ffxfi *f, uint64_t cmd, rl_ffx_pipeline *p, const uint32_t *code, uint32_t size,
                     const rl_ffx_bind *binds, uint32_t nb, const uint8_t *kinds, const uint8_t *images,
                     const pass_binds *pb, uint32_t gx, uint32_t gy, uint32_t gz)
{
    if (!p->pipe && !rl_ffx_pipeline_new(&f->vk, code, size, binds, nb, 0, NULL, 0, f->sampler, p)) {
        rl_log(RL_LOG_WARN, "framegen", "FidelityFX frame interpolation: a pass did not compile on this device");
        return false;
    }
    if (f->used >= SETS)
        return false;
    rlvk_handle set = 0;
    rlvk_descriptor_set_allocate_info da = { .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
                                             .descriptorPool = f->pool,
                                             .descriptorSetCount = 1,
                                             .pSetLayouts = &p->set_layout };
    if (f->vk.vkAllocateDescriptorSets(f->vk.device, &da, &set) != RLVK_SUCCESS)
        return false;
    f->used++;
    rlvk_write_descriptor_set wr[48];
    rlvk_descriptor_image_info ii[48];
    rlvk_descriptor_buffer_info bi[48];
    uint32_t n = 0;
    for (uint32_t i = 0; i < nb; i++) {
        if (binds[i].type == RLVK_DESCRIPTOR_TYPE_SAMPLER)
            continue;
        uint8_t what = kinds[i], image = images[i];
        wr[n] = (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                                             .dstSet = set,
                                             .dstBinding = binds[i].binding,
                                             .descriptorCount = 1,
                                             .descriptorType = (int32_t)binds[i].type };
        if (binds[i].type == RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) {
            uint32_t slot = what == N_CB_FI ? CB_FI : pb->cb_slot;
            uint32_t range = what == N_CB_FI ? sizeof(cb_fi) : what == N_CB_OF ? sizeof(cb_of) : sizeof(cb_pyramid);
            bi[n] = (rlvk_descriptor_buffer_info){ .buffer = f->cb, .offset = slot * CB_SLOT, .range = range };
            wr[n].pBufferInfo = &bi[n];
        } else if (binds[i].type == RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
            bi[n] = (rlvk_descriptor_buffer_info){ .buffer = f->counters, .offset = 0, .range = 24 };
            wr[n].pBufferInfo = &bi[n];
        } else {
            ii[n] = (rlvk_descriptor_image_info){ .imageView = view_of(f, what, image, pb),
                                                   .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL };
            if (!ii[n].imageView)
                return false;
            wr[n].pImageInfo = &ii[n];
        }
        n++;
    }
    f->vk.vkUpdateDescriptorSets(f->vk.device, n, wr, 0, NULL);
    f->vk.vkCmdBindPipeline(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, p->pipe);
    f->vk.vkCmdBindDescriptorSets(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, p->layout, 0, 1, &set, 0, NULL);
    f->vk.vkCmdDispatch(cmd, gx ? gx : 1, gy ? gy : 1, gz ? gz : 1);
    full_barrier(f, cmd);
    return true;
}

/** @brief Records one dispatch of module m (frame interpolation's when fi, else optical flow's). */
static bool run(rl_ffxfi *f, uint64_t cmd, bool fi, uint32_t m, const pass_binds *pb, uint32_t gx, uint32_t gy,
                uint32_t gz)
{
    rl_ffx_pipeline *p = fi ? &f->fi_modules[m] : &f->of_modules[m];
    const uint32_t *code = fi ? rl_ffxfi_modules[m].code : rl_ffxof_modules[m].code;
    uint32_t size = fi ? rl_ffxfi_modules[m].size : rl_ffxof_modules[m].size;
    uint32_t nb = fi ? rl_ffxfi_modules[m].nbinds : rl_ffxof_modules[m].nbinds;
    rl_ffx_bind binds[48];
    uint8_t what[48], image[48];
    if (nb > 48)
        return false;
    for (uint32_t i = 0; i < nb; i++) {
        if (fi) {
            const rl_ffxfi_bind *b = &rl_ffxfi_modules[m].binds[i];
            binds[i] = (rl_ffx_bind){ b->set, b->binding, b->type };
            what[i] = f->fi_what[b->name];
            image[i] = f->fi_image[b->name];
        } else {
            const rl_ffxof_bind *b = &rl_ffxof_modules[m].binds[i];
            binds[i] = (rl_ffx_bind){ b->set, b->binding, b->type };
            what[i] = f->of_what[b->name];
            image[i] = f->of_image[b->name];
        }
    }
    return dispatch(f, cmd, p, code, size, binds, nb, what, image, pb, gx, gy, gz);
}

/** @brief Check tentative motion before the interpolation passes consume it. The score words follow FI's counters. */
static bool gate_camera(rl_ffxfi *f, uint64_t cmd, uint32_t gx, uint32_t gy)
{
    static const rl_ffx_bind binds[] = {
        { 0, 0, RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER }, { 0, 1, RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER },
        { 0, 2, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE },  { 0, 3, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
        { 0, 4, RLVK_DESCRIPTOR_TYPE_SAMPLER },        { 0, 5, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
        { 0, 6, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    };
    static const uint8_t kinds[] = { N_CB_FI, N_COUNTERS, N_FIXED, N_FIXED, N_SAMPLER, N_CURRENT_SOURCE,
                                     N_PREVIOUS_SOURCE };
    static const uint8_t images[7] = { [2] = R_DILATED_MOTION_VECTORS, [3] = R_OF_VECTOR };
    const uint32_t zero[2] = { 0 };
    f->vk.vkCmdUpdateBuffer(cmd, f->counters, 16, sizeof zero, zero);
    full_barrier(f, cmd);
    return dispatch(f, cmd, &f->gate_sum, rl_post_spv_fg_gate_sum, sizeof rl_post_spv_fg_gate_sum, binds, 7, kinds,
                    images, NULL, gx, gy, 1) &&
           dispatch(f, cmd, &f->gate_apply, rl_post_spv_fg_gate_apply, sizeof rl_post_spv_fg_gate_apply, binds, 7, kinds,
                    images, NULL, gx, gy, 1);
}

/** @brief ffxSpdSetup: the dispatch size and constants of a pyramid over a w by h rectangle. */
static void spd_setup(uint32_t w, uint32_t h, int32_t mips, uint32_t groups[2], cb_pyramid *c)
{
    groups[0] = (w - 1) / 64 + 1;
    groups[1] = (h - 1) / 64 + 1;
    c->work_group_offset[0] = c->work_group_offset[1] = 0;
    c->num_work_groups = groups[0] * groups[1];
    uint32_t big = w > h ? w : h;
    c->mips = mips >= 0 ? (uint32_t)mips : (uint32_t)fminf(floorf(log2f((float)big)), 12.0f);
}

/** @brief setupDeviceDepthToViewSpaceDepthParams (not infinite) and the tangent of half the view across the screen. */
static void camera(rl_ffxfi *f, const rl_ffxfi_frame_in *in)
{
    bool inverted = f->options & 4u;
    float lo = fminf(in->camera_near, in->camera_far), hi = fmaxf(in->camera_near, in->camera_far);
    if (inverted) {
        float t = lo;
        lo = hi;
        hi = t;
    }
    float q = hi / (lo - hi);
    f->c.device_to_view_depth[0] = -q;
    f->c.device_to_view_depth[1] = q * lo;
    float aspect = (float)f->render[0] / (float)f->render[1];
    float cot = cosf(0.5f * in->fov_y) / sinf(0.5f * in->fov_y);
    f->c.device_to_view_depth[2] = 1.0f / (cot / aspect);
    f->c.device_to_view_depth[3] = 1.0f / cot;
    float fov_x = atanf(tanf(in->fov_y / 2.0f) * aspect) * 2.0f;
    f->c.tan_half_fov = tanf(fov_x * 0.5f);
}

bool rl_ffxfi_prepare(rl_ffxfi *f, uint64_t cmd, const rl_ffxfi_prepare_in *in)
{
    if (!f || !cmd || !in->depth.handle || !in->motion.handle || !in->display_w || !in->display_h ||
        in->render_w > in->display_w || in->render_h > in->display_h)
        return false;
    if (!f->sized || f->display[0] != in->display_w || f->display[1] != in->display_h)
        if (!make_images(f, in->display_w, in->display_h)) {
            drop_images(f);
            return false;
        }
    if (f->fresh)
        first_use(f, cmd);
    f->options = (in->motion_display_size ? 0u : 1u) | (in->motion_jittered ? 2u : 0u) | (in->depth_inverted ? 4u : 0u);
    f->render[0] = in->render_w, f->render[1] = in->render_h;
    f->c.render_size[0] = (int32_t)in->render_w;
    f->c.render_size[1] = (int32_t)in->render_h;
    f->c.jitter[0] = in->jitter[0];
    f->c.jitter[1] = in->jitter[1];
    float tw = in->motion_display_size ? (float)in->display_w : (float)in->render_w;
    float th = in->motion_display_size ? (float)in->display_h : (float)in->render_h;
    f->c.motion_vector_scale[0] = in->motion_scale[0] / tw;
    f->c.motion_vector_scale[1] = in->motion_scale[1] / th;
    f->vk.vkCmdUpdateBuffer(cmd, f->cb, CB_FI * CB_SLOT, sizeof f->c, &f->c);
    float far = in->depth_inverted ? 0.0f : 1.0f;
    full_barrier(f, cmd);
    rl_ffx_clear(&f->vk, cmd, f->images[R_RECONSTRUCTED_DEPTH_PREVIOUS_FRAME].image, far, far);
    full_barrier(f, cmd);
    f->prep = in;
    pass_binds pb = { 0 };
    bool ok = run(f, cmd, true, rl_ffxfi_pass_module[0][f->options], &pb, (in->render_w + 7) / 8,
                  (in->render_h + 7) / 8, 1);
    f->prep = NULL;
    f->prepared = ok;
    return ok;
}

/** @brief Records FidelityFX optical flow on the frame's colour (ffx_opticalflow.cpp's dispatch). */
static bool optical_flow(rl_ffxfi *f, uint64_t cmd, bool reset, bool hdr)
{
    uint32_t w = f->display[0], h = f->display[1], opt = hdr ? 1u : 0u;
    if (reset) {
        static const uint32_t cleared[] = { R_OF_SCD_TEMP, R_OF_SCD_OUTPUT, R_OF_SCD_HISTOGRAM,
                                            R_OF_SCD_PREVIOUS_HISTOGRAM };
        for (uint32_t i = 0; i < sizeof cleared / sizeof cleared[0]; i++)
            rl_ffx_clear(&f->vk, cmd, f->images[cleared[i]].image, 0.0f, 0.0f);
        for (uint32_t i = R_OF_INPUT_1; i < R_OF_FLOW_1; i++)
            rl_ffx_clear(&f->vk, cmd, f->images[i].image, 0.0f, 0.0f);
        /* The SDK suppresses optical flow through index 5 while its history fills. Our reset
         * dispatch seeds the complete previous luminance pyramid and histogram. Suppress that
         * dispatch only: the very next pair has two real inputs, even after a hitch. */
        f->o.frame_index = 5;
    } else {
        f->o.frame_index++;
    }
    f->o.input_luma_resolution[0] = (int32_t)w;
    f->o.input_luma_resolution[1] = (int32_t)h;
    f->o.pyramid_level_count = OF_LEVELS;
    for (uint32_t l = 0; l < OF_LEVELS; l++) {
        f->o.pyramid_level = l;
        f->vk.vkCmdUpdateBuffer(cmd, f->cb, (CB_OF + l) * CB_SLOT, sizeof f->o, &f->o);
    }
    full_barrier(f, cmd);
    bool odd = f->of_frame & 1;
    uint32_t input = odd ? R_OF_INPUT_2 : R_OF_INPUT_1, previous_input = odd ? R_OF_INPUT_1 : R_OF_INPUT_2;
    pass_binds pb = { .cb_slot = CB_OF, .of_input = input, .of_input_level = input };
    uint32_t groups[2];
    cb_pyramid unused;
    spd_setup(w, h, 4, groups, &unused);
    if (!run(f, cmd, false, rl_ffxof_pass_module[0][opt], &pb, ((w + 1) / 2 + 15) / 16, ((h + 1) / 2 + 15) / 16, 1) ||
        !run(f, cmd, false, rl_ffxof_pass_module[1][opt], &pb, groups[0], groups[1], 1) ||
        !run(f, cmd, false, rl_ffxof_pass_module[2][opt], &pb, ((w / 4) / 3 + 31) / 32, 16, 9) ||
        !run(f, cmd, false, rl_ffxof_pass_module[3][opt], &pb, 9, 3, 1))
        return false;
    for (int32_t level = (int32_t)OF_LEVELS - 1; level >= 0; level--) {
        bool odd_level = level & 1;
        uint32_t flow_a = odd != odd_level ? R_OF_FLOW_2 : R_OF_FLOW_1;
        uint32_t flow_b = odd != odd_level ? R_OF_FLOW_1 : R_OF_FLOW_2;
        uint32_t l = (uint32_t)level, lw = w >> l ? w >> l : 1, lh = h >> l ? h >> l : 1;
        pass_binds s = { .cb_slot = CB_OF + l,
                         .of_input = input + l,
                         .of_previous_input = previous_input + l,
                         .of_flow = flow_a + l,
                         .of_flow_previous = flow_b + l };
        if (!run(f, cmd, false, rl_ffxof_pass_module[4][opt], &s, ((lw + 3) / 4 * 16 + 63) / 64, (lh + 15) / 16, 1))
            return false;
        s.of_flow_previous = flow_a + l;
        s.of_flow = level == 0 ? R_OF_VECTOR : flow_b + l;
        if (!run(f, cmd, false, rl_ffxof_pass_module[5][opt], &s, (f->of_size[l][0] + 15) / 16,
                 (f->of_size[l][1] + 3) / 4, 1))
            return false;
        if (level > 0) {
            s.of_flow = flow_b + l;
            s.of_flow_next = flow_b + l - 1;
            if (!run(f, cmd, false, rl_ffxof_pass_module[6][opt], &s, (f->of_size[l - 1][0] + 3) / 4,
                     (f->of_size[l - 1][1] + 3) / 4, 1))
                return false;
        }
    }
    /* The seed's comparison against cleared histograms is not a cut. Keep its histogram
     * but discard that verdict; all subsequent real scene changes still suppress flow. */
    if (reset) {
        rl_ffx_clear(&f->vk, cmd, f->images[R_OF_SCD_OUTPUT].image, 0.0f, 0.0f);
        full_barrier(f, cmd);
    }
    f->of_frame++;
    return true;
}

bool rl_ffxfi_dispatch(rl_ffxfi *f, uint64_t cmd, const rl_ffxfi_frame_in *in)
{
    if (!f || !cmd || !f->prepared || !in->color.handle || !in->out.handle)
        return false;
    const rl_upscale_image *source = in->hudless.handle ? &in->hudless : &in->color;
    bool keep = !in->previous.handle;
    if (source->width != f->display[0] || source->height != f->display[1] || (keep && !source->image))
        return false;
    if (keep && (!f->previous.image || f->previous_format != source->format))
        if (!make_previous(f, source->format))
            return false;
    if (f->used + SETS_PER_FRAME > SETS)
        return false;
    if (f->fresh)
        first_use(f, cmd);
    bool reset = in->reset || f->dispatches == 0;
    f->dispatches++;
    f->frame = in;
    uint32_t dw = f->display[0], dh = f->display[1], rw = f->render[0], rh = f->render[1];
    f->c.display_size[0] = f->c.max_render_size[0] = (int32_t)dw;
    f->c.display_size[1] = f->c.max_render_size[1] = (int32_t)dh;
    bool part = in->rect_w && in->rect_h && in->rect_x + in->rect_w <= dw && in->rect_y + in->rect_h <= dh;
    f->c.interpolation_rect_base[0] = part ? (int32_t)in->rect_x : 0;
    f->c.interpolation_rect_base[1] = part ? (int32_t)in->rect_y : 0;
    f->c.interpolation_rect_size[0] = f->c.upscaler_target_size[0] = part ? (int32_t)in->rect_w : (int32_t)dw;
    f->c.interpolation_rect_size[1] = f->c.upscaler_target_size[1] = part ? (int32_t)in->rect_h : (int32_t)dh;
    f->c.display_size_rcp[0] = 1.0f / (float)dw;
    f->c.display_size_rcp[1] = 1.0f / (float)dh;
    f->c.camera_near = in->camera_near;
    f->c.camera_far = in->camera_far;
    f->c.reset = reset;
    f->c.delta_time = in->frame_ms;
    /* The final pass compares copied (1) or encoded (2) scenes only without a premultiplied layer (3). */
    f->c.hudless_attached = in->ui ? 3 : in->hudless.handle ? (in->hudless_encoded ? 2 : 1) : 0;
    f->c.distortion_field_size[0] = f->c.distortion_field_size[1] = 1;
    f->c.optical_flow_scale[0] = 1.0f / (float)dw;
    f->c.optical_flow_scale[1] = 1.0f / (float)dh;
    f->c.optical_flow_block_size = OF_BLOCK;
    camera(f, in);
    cb_pyramid game, inpaint;
    uint32_t game_groups[2], inpaint_groups[2];
    spd_setup(rw, rh, -1, game_groups, &game);
    spd_setup(dw, dh, -1, inpaint_groups, &inpaint);
    f->vk.vkCmdUpdateBuffer(cmd, f->cb, CB_FI * CB_SLOT, sizeof f->c, &f->c);
    f->vk.vkCmdUpdateBuffer(cmd, f->cb, CB_PYR_GAME * CB_SLOT, sizeof game, &game);
    f->vk.vkCmdUpdateBuffer(cmd, f->cb, CB_PYR * CB_SLOT, sizeof inpaint, &inpaint);
    bool ok = !f->flow || optical_flow(f, cmd, reset, false);
    /* Flow alone: the flow's colour wins over the zero game motion (the frame pass only reads this bit). */
    uint32_t o = f->options | (in->optical_flow_only && f->flow ? 8u : 0u);
    uint32_t rx = (rw + 7) / 8, ry = (rh + 7) / 8, dx = (dw + 7) / 8, dy = (dh + 7) / 8;
    if (ok && f->flow && !reset && in->gate_camera)
        ok = gate_camera(f, cmd, rx, ry);
    pass_binds pb = { .cb_slot = CB_PYR_GAME, .of_flow = R_OF_VECTOR };
    ok = ok && run(f, cmd, true, rl_ffxfi_pass_module[1][o], &pb, rx, ry, 1);
    if (ok && !reset) {
        float far = (o & 4u) ? 0.0f : 1.0f;
        rl_ffx_clear(&f->vk, cmd, f->images[R_RECONSTRUCTED_DEPTH_INTERPOLATED_FRAME].image, far, far);
        full_barrier(f, cmd);
        uint32_t ox = (uint32_t)((float)dw / (float)OF_BLOCK + 7.0f) / 8;
        uint32_t oy = (uint32_t)((float)dh / (float)OF_BLOCK + 7.0f) / 8;
        ok = run(f, cmd, true, rl_ffxfi_pass_module[2][o], &pb, rx, ry, 1) &&
             run(f, cmd, true, rl_ffxfi_pass_module[3][o], &pb, rx, ry, 1) &&
             run(f, cmd, true, rl_ffxfi_pass_module[4][o], &pb, game_groups[0], game_groups[1], 1) &&
             run(f, cmd, true, rl_ffxfi_pass_module[5][o], &pb, ox, oy, 1) &&
             run(f, cmd, true, rl_ffxfi_pass_module[6][o], &pb, rx, ry, 1);
    }
    pb.cb_slot = CB_PYR;
    ok = ok && run(f, cmd, true, rl_ffxfi_pass_module[7][o], &pb, dx, dy, 1) &&
         run(f, cmd, true, rl_ffxfi_pass_module[8][o], &pb, inpaint_groups[0], inpaint_groups[1], 1);
    if (ok && in->alternate_ui) {
        rlvk_image_copy copy = { .srcSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .dstSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .extent = { dw, dh, 1 } };
        f->vk.vkCmdCopyImage(cmd, in->out.image, RLVK_IMAGE_LAYOUT_GENERAL, in->alternate_out.image,
                             RLVK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        full_barrier(f, cmd);
        rl_ffxfi_frame_in alt = *in;
        alt.out = in->alternate_out;
        alt.ui = in->alternate_ui;
        f->frame = &alt;
        ok = run(f, cmd, true, rl_ffxfi_pass_module[9][o], &pb, dx, dy, 1);
        f->frame = in;
    }
    ok = ok && run(f, cmd, true, rl_ffxfi_pass_module[9][o], &pb, dx, dy, 1);
    if (ok && keep) {
        rlvk_image_copy c = { .srcSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                              .dstSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                              .extent = { dw, dh, 1 } };
        f->vk.vkCmdCopyImage(cmd, source->image, RLVK_IMAGE_LAYOUT_GENERAL, f->previous.image,
                             RLVK_IMAGE_LAYOUT_GENERAL, 1, &c);
        full_barrier(f, cmd);
    }
    if (ok)
        dump(f, cmd);
    f->frame = NULL;
    f->prepared = false;
    return ok;
}

bool rl_ffxfi_has_optical_flow(const rl_ffxfi *f)
{
    return f && f->flow;
}

void rl_ffxfi_retire(rl_ffxfi *f)
{
    if (!f || !f->pool)
        return;
    f->vk.vkResetDescriptorPool(f->vk.device, f->pool, 0);
    rl_ffx_dump_retire(f->dump, &f->vk);
    f->used = 0;
}
