/**
 * @file upscale.c
 * @brief The upscaler stage (upscale.h): relift's spatial choices as one compute pass (shaders/upscale.comp, its
 * SPIR-V in post_data.h), on the device and command buffer the caller gives.
 *
 * Each record takes one descriptor set from a fixed ring; rl_upscaler_retire, called once the GPU has finished the
 * records, makes the whole ring free again. The stage loads its own device functions through the caller's
 * vkGetDeviceProcAddr, so it works on the window pipeline's device and on a guest layer's alike.
 */
#include <relift/upscale.h>
#include <relift/sceneup.h>
#include <relift/settings.h>

#include "core.h"
#include "fsr2.h"
#include "fsr3.h"
#include "taa.h"
#include "dlss.h"
#include "vendorup.h"
#include "xess.h"
#include "fsr4.h"
#include "scenein.h"
#include "slotpool.h"
#include "metalfx.h"
#include "framegen.h"
#include "hostlib.h"
#include "post_data.h"
#include "vkmin.h"
#include "spirvval.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define GROUP 8u
#define SETS 64u
#define LANCZOS_LOBES 3

/** @brief The device functions the stage calls, as X(name, return type, parameters). */
#define UPSCALE_FNS(X)                                                                                                 \
    X(vkCreateShaderModule, rlvk_result,                                                                              \
      (rlvk_handle, const rlvk_shader_module_create_info *, const void *, rlvk_handle *))                             \
    X(vkDestroyShaderModule, void, (rlvk_handle, rlvk_handle, const void *))                                          \
    X(vkCreateDescriptorSetLayout, rlvk_result,                                                                       \
      (rlvk_handle, const rlvk_descriptor_set_layout_create_info *, const void *, rlvk_handle *))                     \
    X(vkDestroyDescriptorSetLayout, void, (rlvk_handle, rlvk_handle, const void *))                                   \
    X(vkCreatePipelineLayout, rlvk_result,                                                                            \
      (rlvk_handle, const rlvk_pipeline_layout_create_info *, const void *, rlvk_handle *))                           \
    X(vkDestroyPipelineLayout, void, (rlvk_handle, rlvk_handle, const void *))                                        \
    X(vkCreateComputePipelines, rlvk_result,                                                                          \
      (rlvk_handle, rlvk_handle, uint32_t, const rlvk_compute_pipeline_create_info *, const void *, rlvk_handle *))   \
    X(vkDestroyPipeline, void, (rlvk_handle, rlvk_handle, const void *))                                              \
    X(vkCreateDescriptorPool, rlvk_result,                                                                            \
      (rlvk_handle, const rlvk_descriptor_pool_create_info *, const void *, rlvk_handle *))                           \
    X(vkDestroyDescriptorPool, void, (rlvk_handle, rlvk_handle, const void *))                                        \
    X(vkAllocateDescriptorSets, rlvk_result, (rlvk_handle, const rlvk_descriptor_set_allocate_info *, rlvk_handle *))  \
    X(vkUpdateDescriptorSets, void,                                                                                   \
      (rlvk_handle, uint32_t, const rlvk_write_descriptor_set *, uint32_t, const void *))                             \
    X(vkCreateSampler, rlvk_result, (rlvk_handle, const rlvk_sampler_create_info *, const void *, rlvk_handle *))     \
    X(vkDestroySampler, void, (rlvk_handle, rlvk_handle, const void *))                                               \
    X(vkCmdBindPipeline, void, (rlvk_handle, int32_t, rlvk_handle))                                                   \
    X(vkCmdBindDescriptorSets, void,                                                                                  \
      (rlvk_handle, int32_t, rlvk_handle, uint32_t, uint32_t, const rlvk_handle *, uint32_t, const uint32_t *))       \
    X(vkCmdPushConstants, void, (rlvk_handle, rlvk_handle, rlvk_flags, uint32_t, uint32_t, const void *))             \
    X(vkCmdDispatch, void, (rlvk_handle, uint32_t, uint32_t, uint32_t))                                               \
    X(vkCmdPipelineBarrier, void,                                                                                     \
      (rlvk_handle, rlvk_flags, rlvk_flags, rlvk_flags, uint32_t, const rlvk_memory_barrier *, uint32_t, const void *, \
       uint32_t, const void *))                                                                                       \
    X(vkCreateBuffer, rlvk_result, (rlvk_handle, const rlvk_buffer_create_info *, const void *, rlvk_handle *))       \
    X(vkDestroyBuffer, void, (rlvk_handle, rlvk_handle, const void *))                                                \
    X(vkGetBufferMemoryRequirements, void, (rlvk_handle, rlvk_handle, rlvk_memory_requirements *))                    \
    X(vkAllocateMemory, rlvk_result, (rlvk_handle, const rlvk_memory_allocate_info *, const void *, rlvk_handle *))   \
    X(vkFreeMemory, void, (rlvk_handle, rlvk_handle, const void *))                                                   \
    X(vkBindBufferMemory, rlvk_result, (rlvk_handle, rlvk_handle, rlvk_handle, rlvk_size))

/** @brief The push constants of upscale.comp (Params). */
typedef struct params {
    int32_t src[4], dst[4];
    int32_t src_pitch[2], dst_pitch[2];
    int32_t mode, lobes;
    float step[2], ratio[2], offset[2];
} params;

/** @brief The push constants of fsr1.comp (Params). */
typedef struct fsr_params {
    int32_t src[4], dst[4];
    int32_t src_pitch[2], dst_pitch[2];
    int32_t pass;
    float stops;
    float offset[2];
} fsr_params;

/** @brief The push constants of nis.comp (Params): upscale.comp's, then NIS's sharpness (0 to 1). */
typedef struct nis_params {
    params base;
    float sharp;
} nis_params;

/** @brief NVScaler's blocks (NIS_BLOCK_WIDTH, NIS_BLOCK_HEIGHT in nis.comp) and the scales it takes (NIS_Config.h). */
#define NIS_BLOCK_W 32u
#define NIS_BLOCK_H 24u
#define NIS_MIN_STEP 0.5f
#define NIS_DEFAULT_SHARPNESS 0.5f

/** @brief upscale.comp's modes. */
enum { MODE_COPY, MODE_NEAREST, MODE_BILINEAR, MODE_SHARP_BILINEAR, MODE_LANCZOS };

/** @brief RCAS's sharpness in stops below its strongest when the inputs ask for none: FidelityFX's sample default. */
#define FSR1_DEFAULT_STOPS 0.25f

/** @brief A device buffer and its memory. */
typedef struct work_buf {
    rlvk_handle buffer, memory;
    rlvk_size size;
} work_buf;

struct rl_upscaler {
#define UPSCALE_FN_FIELD(name, ret, args) ret(RLVK_CALL *name) args;
    UPSCALE_FNS(UPSCALE_FN_FIELD)
#undef UPSCALE_FN_FIELD
    rlvk_handle device, set_layout, layout, pipe, pipe_lanczos, pool, sampler;
    rlvk_handle sets[RL_SLOT_POOLS][SETS];
    rl_slot_pools slots;
    /** @brief The batch slot being recorded, and the slots (a bit each) whose batches hold records of this stage. */
    uint32_t slot, held;
    rlvk_memory_properties mem;
    /** @brief FSR 1's buffer between its passes, and the one it replaced while records may still use it. */
    work_buf work, old;
    /** @brief FSR 2, for the FSR 2 choice on images; frames without depth and motion vectors run FSR 1. */
    rl_fsr2 *fsr2;
    /** @brief The FSR 3 upscaler, for its choice on images; frames without depth and motion vectors run FSR 1. */
    rl_fsr3 *fsr3;
    /** @brief relift's TAA, for its choice on images; frames without depth and motion vectors run bilinear. */
    rl_taa *taa;
#ifdef RL_HAS_METALFX
    rl_metalfx *metal;
#endif
    /** @brief NVIDIA DLSS, for its choice on images where it starts; frames without its inputs run FSR 1. */
    rl_dlss *dlss;
    rl_vendor vendor;
    xe_api xe;
    f4_api amd;
    uint32_t recorded;
    /** @brief The camera motion and colour decode passes, made the first time a frame asks for them. */
    rl_scenein *scene;
    /** @brief The device, for the passes made later. */
    rl_post_device dev;
    uint32_t used, choice, kind;
    uint32_t fallback;
};

/** @brief A replacement may be created before the previous stage retires. */
static atomic_uint g_replacements[RL_UPSCALE_CHOICES];

static const char *replacement_notice(uint32_t actual)
{
    return actual == RL_UPSCALE_FSR2 ? "DLSS unavailable; using FSR 2" : "DLSS unavailable; using FSR 1";
}

const char *rl_upscale_fallback_notice(uint32_t choice)
{
    if (choice == RL_UPSCALE_DLSS) {
        if (atomic_load(&g_replacements[RL_UPSCALE_FSR2]))
            return replacement_notice(RL_UPSCALE_FSR2);
        if (atomic_load(&g_replacements[RL_UPSCALE_FSR1]))
            return replacement_notice(RL_UPSCALE_FSR1);
    }
    return NULL;
}

static bool is_metalfx(uint32_t c)
{
    return c == RL_UPSCALE_METALFX_SPATIAL || c == RL_UPSCALE_METALFX_TEMPORAL;
}

static bool is_fsr1(const rl_upscaler *u)
{
    return u->choice == RL_UPSCALE_ASR || u->choice == RL_UPSCALE_FSR1 || u->choice == RL_UPSCALE_FSR2 ||
           u->choice == RL_UPSCALE_FSR3 ||
           u->choice == RL_UPSCALE_DLSS || u->choice == RL_UPSCALE_XESS || u->choice == RL_UPSCALE_FSR4 ||
           is_metalfx(u->choice);
}

static bool is_nis(const rl_upscaler *u) { return u->choice == RL_UPSCALE_NIS; }

static bool is_sgsr(const rl_upscaler *u)
{
    return u->choice == RL_UPSCALE_SGSR || u->choice == RL_UPSCALE_SGSR2;
}

static const char *const g_names[RL_UPSCALE_CHOICES] = {
    "auto", "game", "off", "nearest", "bilinear", "sharp_bilinear", "lanczos", "fsr1", "fsr2", "fsr3", "taa", "dlss",
    "fsr4", "xess", "nis", "sgsr", "sgsr2", "asr", "metalfx-spatial", "metalfx-temporal", "smaa_t2x",
};

const char *rl_upscale_name(uint32_t choice) { return choice < RL_UPSCALE_CHOICES ? g_names[choice] : "?"; }

bool rl_upscale_built(uint32_t choice)
{
    switch (choice) {
#ifndef RL_HAS_SGSR2
    case RL_UPSCALE_SGSR2: return false;
#endif
#ifndef RL_HAS_METALFX
    case RL_UPSCALE_METALFX_SPATIAL:
    case RL_UPSCALE_METALFX_TEMPORAL: return false;
#endif
#ifndef RL_HAS_SMAA_T2X
    case RL_UPSCALE_SMAA_T2X: return false;
#endif
    default: return choice < RL_UPSCALE_CHOICES;
    }
}

bool rl_upscale_temporal(uint32_t choice)
{
    return choice == RL_UPSCALE_ASR || choice == RL_UPSCALE_FSR2 || choice == RL_UPSCALE_FSR3 ||
           choice == RL_UPSCALE_TAA || choice == RL_UPSCALE_DLSS || choice == RL_UPSCALE_FSR4 || choice == RL_UPSCALE_XESS ||
           choice == RL_UPSCALE_SGSR2 || choice == RL_UPSCALE_SMAA_T2X || choice == RL_UPSCALE_METALFX_TEMPORAL;
}

float rl_upscale_lod_bias_share(uint32_t choice, float share)
{
    if (!(share > 0.0f) || (choice != RL_UPSCALE_ASR && choice != RL_UPSCALE_FSR2 && choice != RL_UPSCALE_FSR3 &&
                            choice != RL_UPSCALE_DLSS))
        return 0.0f;
    float b = log2f(share / 0.75f);
    if (choice == RL_UPSCALE_DLSS)
        return b - 1.0f;
    return b < 0.0f ? b : 0.0f;
}

uint32_t rl_upscale_spatial(uint32_t choice)
{
    if (choice == RL_UPSCALE_METALFX_TEMPORAL)
        return RL_UPSCALE_METALFX_SPATIAL;
    if (choice == RL_UPSCALE_SGSR2)
        return RL_UPSCALE_SGSR;
    if (choice == RL_UPSCALE_TAA || choice == RL_UPSCALE_SMAA_T2X)
        return RL_UPSCALE_BILINEAR;
    if (rl_upscale_temporal(choice))
        return RL_UPSCALE_FSR1;
    return choice <= RL_UPSCALE_GAME || choice >= RL_UPSCALE_CHOICES ? RL_UPSCALE_OFF : choice;
}

/** @brief PCI vendor ids of GPUs auto treats as integrated or mobile. */
#define VENDOR_ARM 0x13b5u
#define VENDOR_QUALCOMM 0x5143u
#define VENDOR_APPLE 0x106bu
#define VENDOR_INTEL 0x8086u
#define VENDOR_AMD 0x1002u

/** @brief device's VkPhysicalDeviceType and PCI vendor id, or 0 and 0 when they cannot be read. */
static void device_kind(const rl_post_device *device, int32_t *type, uint32_t *vendor)
{
    *type = 0;
    *vendor = 0;
    void *raw = rl_hostlib_vulkan_gipa();
    void *(RLVK_CALL *gipa)(rlvk_handle, const char *);
    memcpy(&gipa, &raw, sizeof gipa);
    void *fp = raw ? gipa(device->instance, "vkGetPhysicalDeviceProperties") : NULL;
    if (!fp)
        return;
    struct {
        uint32_t api, driver, vendor, device;
        int32_t type;
        uint8_t rest[1024];
    } props;
    void(RLVK_CALL * get)(rlvk_handle, void *);
    memcpy(&get, &fp, sizeof get);
    get(device->physical_device, &props);
    *type = props.type;
    *vendor = props.vendor;
}

static bool g_in_frame;
static uint32_t g_networks;

void rl_upscale_network_ref(bool added)
{
    if (added)
        __atomic_add_fetch(&g_networks, 1, __ATOMIC_RELEASE);
    else
        __atomic_sub_fetch(&g_networks, 1, __ATOMIC_RELEASE);
}

bool rl_upscale_has_network(void) { return __atomic_load_n(&g_networks, __ATOMIC_ACQUIRE) != 0; }
static uint32_t g_effective;

uint32_t rl_upscale_effective(void) { return __atomic_load_n(&g_effective, __ATOMIC_ACQUIRE); }

static bool recorded(rl_upscaler *u, uint32_t choice, bool ok)
{
    if (ok && u->kind == RL_UPSCALE_IMAGES) {
        u->recorded = choice;
        __atomic_store_n(&g_effective, choice, __ATOMIC_RELEASE);
    }
    return ok;
}

static uint32_t g_auto_stage;

uint32_t rl_upscale_auto_stage(void) { return __atomic_load_n(&g_auto_stage, __ATOMIC_ACQUIRE); }

void rl_upscale_set_in_frame(bool active) { __atomic_store_n(&g_in_frame, active, __ATOMIC_RELEASE); }

void rl_upscale_in_frame(void) { rl_upscale_set_in_frame(true); }

bool rl_upscale_window_off(void) { return __atomic_load_n(&g_in_frame, __ATOMIC_ACQUIRE); }

uint32_t rl_upscale_pick(int32_t device_type, uint32_t vendor_id, bool dlss_runs, const char **why)
{
    bool mobile = vendor_id == VENDOR_ARM || vendor_id == VENDOR_QUALCOMM || vendor_id == VENDOR_APPLE ||
                  (vendor_id == VENDOR_INTEL && device_type != RLVK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU);
    if (mobile || device_type != RLVK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
        *why = mobile ? "an integrated or mobile GPU, where relift's TAA is the best look for its cost"
                      : "not a discrete GPU, where relift's TAA is the best look for its cost";
        return RL_UPSCALE_TAA;
    }
    if (vendor_id == VENDOR_AMD) {
        *why = "a discrete AMD GPU, which runs FSR 3";
        return RL_UPSCALE_FSR3;
    }
    *why = dlss_runs ? "a discrete NVIDIA GPU with NVIDIA's DLSS library found"
                     : "a discrete GPU without DLSS (another vendor, or no DLSS library found)";
    return dlss_runs ? RL_UPSCALE_DLSS : RL_UPSCALE_FALLBACK_TEMPORAL;
}

uint32_t rl_upscaler_choice(const rl_upscaler *u) { return u ? u->choice : RL_UPSCALE_OFF; }

uint32_t rl_upscale_native_aa(uint32_t aa)
{
    switch (aa) {
    case RL_POST_AA_TAA: return RL_UPSCALE_TAA;
    case RL_POST_AA_DLAA: return RL_UPSCALE_DLSS;
    case RL_POST_AA_FSR2: return RL_UPSCALE_FSR2;
    case RL_POST_AA_FSR3: return RL_UPSCALE_FSR3;
    case RL_POST_AA_SMAA_T2X: return RL_UPSCALE_SMAA_T2X;
    default: return RL_UPSCALE_OFF;
    }
}

uint32_t rl_upscale_resolve(uint32_t choice, bool in_frame, bool game_ok)
{
    if (!in_frame)
        return rl_upscale_spatial(choice);
    uint32_t native = rl_upscale_native_aa(rl_setting_enum("picture.aa"));
    if (native != RL_UPSCALE_OFF)
        return native;
    if (choice == RL_UPSCALE_AUTO && game_ok) {
        __atomic_store_n(&g_auto_stage, RL_UPSCALE_GAME, __ATOMIC_RELEASE);
        return RL_UPSCALE_GAME;
    }
    return choice < RL_UPSCALE_CHOICES ? choice : RL_UPSCALE_BILINEAR;
}

void rl_upscale_steps(const rl_upscale_rect *in, const rl_upscale_rect *out, float step[2], float ratio[2])
{
    step[0] = (float)in->width / (float)out->width;
    step[1] = (float)in->height / (float)out->height;
    ratio[0] = (float)out->width / (float)in->width;
    ratio[1] = (float)out->height / (float)in->height;
}

void rl_upscale_map(const rl_upscale_rect *in, const rl_upscale_rect *out, uint32_t x, uint32_t y, float src[2])
{
    float step[2], ratio[2];
    rl_upscale_steps(in, out, step, ratio);
    src[0] = ((float)x + 0.5f) * step[0] + (float)in->x;
    src[1] = ((float)y + 0.5f) * step[1] + (float)in->y;
}

static bool failed(rl_upscaler *u, const char *what, rlvk_result r)
{
    rl_log(RL_LOG_WARN, "upscale", "the %s upscaler did not start: %s failed (VkResult %d)", rl_upscale_name(u->choice),
           what, (int)r);
    rl_upscaler_free(u);
    return false;
}

/** @brief A compute pipeline of u's layout from a SPIR-V program. */
static rlvk_result pipeline(rl_upscaler *u, const uint32_t *code, size_t bytes, rlvk_handle *out)
{
    rlvk_shader_module_create_info sm = {
        .sType = RLVK_ST_SHADER_MODULE_CREATE_INFO, .codeSize = bytes, .pCode = code
    };
    rlvk_handle module = 0;
    rl_spirv_check(sm.pCode, sm.codeSize / 4, "an upscaler program");
    rlvk_result r = u->vkCreateShaderModule(u->device, &sm, NULL, &module);
    if (r != RLVK_SUCCESS)
        return r;
    rlvk_compute_pipeline_create_info cp = {
        .sType = RLVK_ST_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = RLVK_ST_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = RLVK_SHADER_STAGE_COMPUTE_BIT,
                   .module = module,
                   .pName = "main" },
        .layout = u->layout,
        .basePipelineIndex = -1,
    };
    r = u->vkCreateComputePipelines(u->device, 0, 1, &cp, NULL, out);
    u->vkDestroyShaderModule(u->device, module, NULL);
    return r;
}

/** @brief Makes the current slot's descriptor pool and the sets its records take. */
static rlvk_result new_pool(rl_upscaler *u)
{
    bool buffers = u->kind == RL_UPSCALE_BUFFERS, fsr = is_fsr1(u);
    int32_t in_type = buffers ? RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER : RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    int32_t out_type = buffers ? RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER : RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    rlvk_descriptor_pool_size ps[3] = { { in_type, SETS }, { out_type, SETS }, { RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, SETS } };
    rlvk_descriptor_pool_create_info dp = {
        .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = SETS, .poolSizeCount = fsr ? 3 : 2, .pPoolSizes = ps
    };
    rlvk_handle pool;
    rlvk_result r = u->vkCreateDescriptorPool(u->device, &dp, NULL, &pool);
    if (r != RLVK_SUCCESS)
        return r;
    rlvk_handle layouts[SETS];
    for (uint32_t i = 0; i < SETS; i++)
        layouts[i] = u->set_layout;
    rlvk_descriptor_set_allocate_info da = {
        .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = pool,
        .descriptorSetCount = SETS,
        .pSetLayouts = layouts,
    };
    rlvk_handle sets[SETS];
    r = u->vkAllocateDescriptorSets(u->device, &da, sets);
    if (r != RLVK_SUCCESS) {
        u->vkDestroyDescriptorPool(u->device, pool, NULL);
        return r;
    }
    memcpy(u->sets[u->slots.cur], sets, sizeof sets);
    u->pool = pool;
    return RLVK_SUCCESS;
}

static bool make(rl_upscaler *u)
{
    bool buffers = u->kind == RL_UPSCALE_BUFFERS, fsr = is_fsr1(u);
    int32_t in_type = buffers ? RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER : RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    int32_t out_type = buffers ? RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER : RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    rlvk_descriptor_set_layout_binding bind[3] = {
        { .binding = 0, .descriptorType = in_type, .descriptorCount = 1, .stageFlags = RLVK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = fsr ? 2 : 1,
          .descriptorType = out_type,
          .descriptorCount = 1,
          .stageFlags = RLVK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 1,
          .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .descriptorCount = 1,
          .stageFlags = RLVK_SHADER_STAGE_COMPUTE_BIT },
    };
    rlvk_descriptor_set_layout_create_info sl = {
        .sType = RLVK_ST_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = fsr ? 3 : 2, .pBindings = bind
    };
    rlvk_result r = u->vkCreateDescriptorSetLayout(u->device, &sl, NULL, &u->set_layout);
    if (r != RLVK_SUCCESS)
        return failed(u, "vkCreateDescriptorSetLayout", r);
    rlvk_push_constant_range pcr = { .stageFlags = RLVK_SHADER_STAGE_COMPUTE_BIT,
                                     .size = fsr ? sizeof(fsr_params) : is_nis(u) ? sizeof(nis_params) : sizeof(params) };
    rlvk_pipeline_layout_create_info pl = { .sType = RLVK_ST_PIPELINE_LAYOUT_CREATE_INFO,
                                            .setLayoutCount = 1,
                                            .pSetLayouts = &u->set_layout,
                                            .pushConstantRangeCount = 1,
                                            .pPushConstantRanges = &pcr };
    r = u->vkCreatePipelineLayout(u->device, &pl, NULL, &u->layout);
    if (r != RLVK_SUCCESS)
        return failed(u, "vkCreatePipelineLayout", r);
    const uint32_t *code = fsr ? (buffers ? rl_post_spv_fsr1_buffers : rl_post_spv_fsr1)
                           : is_nis(u) ? (buffers ? rl_post_spv_nis_buffers : rl_post_spv_nis)
                           : is_sgsr(u) ? (buffers ? rl_post_spv_sgsr_buffers : rl_post_spv_sgsr)
                                       : (buffers ? rl_post_spv_upscale_buffers : rl_post_spv_upscale);
    size_t bytes = fsr ? (buffers ? sizeof rl_post_spv_fsr1_buffers : sizeof rl_post_spv_fsr1)
                   : is_nis(u) ? (buffers ? sizeof rl_post_spv_nis_buffers : sizeof rl_post_spv_nis)
                   : is_sgsr(u) ? (buffers ? sizeof rl_post_spv_sgsr_buffers : sizeof rl_post_spv_sgsr)
                               : (buffers ? sizeof rl_post_spv_upscale_buffers : sizeof rl_post_spv_upscale);
    r = pipeline(u, code, bytes, &u->pipe);
    if (r != RLVK_SUCCESS)
        return failed(u, "the compute pipeline", r);
    if (is_nis(u)) {
        r = pipeline(u, buffers ? rl_post_spv_upscale_buffers : rl_post_spv_upscale,
                     buffers ? sizeof rl_post_spv_upscale_buffers : sizeof rl_post_spv_upscale, &u->pipe_lanczos);
        if (r != RLVK_SUCCESS)
            return failed(u, "the compute pipeline", r);
    }
    r = new_pool(u);
    if (r != RLVK_SUCCESS)
        return failed(u, "the descriptor pool", r);
    if (!buffers) {
        rlvk_sampler_create_info si = {
            .sType = RLVK_ST_SAMPLER_CREATE_INFO,
            .magFilter = RLVK_FILTER_NEAREST,
            .minFilter = RLVK_FILTER_NEAREST,
            .addressModeU = RLVK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeV = RLVK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeW = RLVK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .maxAnisotropy = 1.0f,
        };
        r = u->vkCreateSampler(u->device, &si, NULL, &u->sampler);
        if (r != RLVK_SUCCESS)
            return failed(u, "vkCreateSampler", r);
    }
    return true;
}

rl_upscaler *rl_upscaler_new(const rl_post_device *device, uint32_t choice, uint32_t kind)
{
    if (choice == RL_UPSCALE_AUTO && kind == RL_UPSCALE_BUFFERS)
        choice = rl_upscale_spatial(choice);
    if (choice == RL_UPSCALE_GAME || (!rl_upscale_built(choice) && !is_metalfx(choice)) || kind > RL_UPSCALE_BUFFERS || !device ||
        !device->device || !device->get_device_proc_addr) {
        rl_log(RL_LOG_WARN, "upscale", "the %s upscaler is not one relift runs", rl_upscale_name(choice));
        return NULL;
    }
    rl_upscaler *u = calloc(1, sizeof *u);
    if (!u)
        return NULL;
    u->device = device->device;
    u->dev = *device;
    u->choice = choice;
    u->kind = kind;
    void *(RLVK_CALL *gdpa)(rlvk_handle, const char *);
    memcpy(&gdpa, &device->get_device_proc_addr, sizeof gdpa);
#define UPSCALE_LOAD(name, ret, args)                                                                                  \
    u->name = (ret(RLVK_CALL *) args)gdpa(u->device, #name);                                                         \
    if (!u->name) {                                                                                                    \
        failed(u, #name " lookup", 0);                                                                                 \
        return NULL;                                                                                                   \
    }
    UPSCALE_FNS(UPSCALE_LOAD)
#undef UPSCALE_LOAD
    if (rl_upscale_temporal(choice) && kind == RL_UPSCALE_BUFFERS)
        u->choice = rl_upscale_spatial(choice);
    if (is_metalfx(u->choice)) {
#ifdef RL_HAS_METALFX
        u->metal = rl_metalfx_new(device, kind == RL_UPSCALE_BUFFERS, u->choice == RL_UPSCALE_METALFX_TEMPORAL);
        if (!u->metal)
#endif
        {
            rl_log(RL_LOG_INFO, "upscale", "%s unavailable; using FSR 1", rl_upscale_name(u->choice));
            u->choice = RL_UPSCALE_FSR1;
        }
    }
    bool picked = u->choice == RL_UPSCALE_AUTO;
    if (picked) {
        int32_t type = 0;
        uint32_t vendor = 0;
        device_kind(device, &type, &vendor);
        const char *why = "";
        bool discrete = rl_upscale_pick(type, vendor, true, &why) == RL_UPSCALE_DLSS;
        u->dlss = discrete ? rl_dlss_new(device) : NULL;
        u->choice = rl_upscale_pick(type, vendor, u->dlss != NULL, &why);
        rl_log(RL_LOG_INFO, "upscale", "auto runs the %s upscaler: %s", g_names[u->choice], why);
    }
    if (u->choice == RL_UPSCALE_DLSS && !u->dlss && !(u->dlss = rl_dlss_new(device)))
        u->choice = RL_UPSCALE_FALLBACK_TEMPORAL;
    if (u->choice == RL_UPSCALE_FSR4 || u->choice == RL_UPSCALE_XESS) {
        rl_vendor_kind k = u->choice == RL_UPSCALE_XESS ? RL_VENDOR_XESS : RL_VENDOR_FSR4;
        char why[400] = "";
        if (rl_vendor_ready(k, device->device, why, sizeof why)) {
            if (k == RL_VENDOR_FSR4)
                u->amd = rl_fsr4_api();
            else
                u->xe = rl_xess_api();
        } else {
            rl_log(RL_LOG_INFO, "upscale", "%s: %s; using fsr2", rl_vendor_label(k), why);
            u->choice = RL_UPSCALE_FALLBACK_TEMPORAL;
        }
        u->vendor.dev = *device;
        u->vendor.barrier = u->vkCmdPipelineBarrier;
    }
    if (u->choice == RL_UPSCALE_FSR3 && !(u->fsr3 = rl_fsr3_new(device))) {
        rl_log(RL_LOG_WARN, "upscale", "the fsr3 upscaler runs %s instead", picked ? "FSR 2" : "FSR 1");
        if (picked)
            u->choice = RL_UPSCALE_FSR2;
    }
    if (u->choice == RL_UPSCALE_ASR && !(u->fsr2 = rl_fsr2_new(device, true))) {
        rl_log(RL_LOG_WARN, "upscale", "the asr upscaler runs FSR 2 instead");
        u->choice = RL_UPSCALE_FSR2;
    }
    if (u->choice == RL_UPSCALE_FSR2 && !(u->fsr2 = rl_fsr2_new(device, false))) {
        rl_log(RL_LOG_WARN, "upscale", "the fsr2 upscaler runs %s instead", picked ? "taa" : "FSR 1");
        if (picked)
            u->choice = RL_UPSCALE_TAA;
    }
    if ((u->choice == RL_UPSCALE_TAA || u->choice == RL_UPSCALE_SGSR2 || u->choice == RL_UPSCALE_SMAA_T2X) &&
        !(u->taa = rl_taa_new(device, u->choice))) {
        uint32_t fallback = rl_upscale_spatial(u->choice);
        rl_log(RL_LOG_WARN, "upscale", "the %s upscaler runs %s instead", g_names[u->choice], g_names[fallback]);
        if (u->choice != RL_UPSCALE_TAA)
            u->choice = fallback;
    }
    if (is_fsr1(u)) {
        void *(RLVK_CALL *gipa)(rlvk_handle, const char *);
        void *raw = rl_hostlib_vulkan_gipa();
        memcpy(&gipa, &raw, sizeof gipa);
        void (RLVK_CALL *props)(rlvk_handle, rlvk_memory_properties *);
        void *fp = raw ? gipa(device->instance, "vkGetPhysicalDeviceMemoryProperties") : NULL;
        memcpy(&props, &fp, sizeof props);
        if (!fp) {
            failed(u, "vkGetPhysicalDeviceMemoryProperties lookup", 0);
            return NULL;
        }
        props(device->physical_device, &u->mem);
    }
    if (!make(u))
        return NULL;
    if (choice == RL_UPSCALE_DLSS && !u->dlss) {
        u->fallback = u->choice = u->fsr2 ? RL_UPSCALE_FSR2 : RL_UPSCALE_FSR1;
        atomic_fetch_add(&g_replacements[u->fallback], 1);
        rl_log(RL_LOG_WARN, "upscale", "%s", replacement_notice(u->fallback));
    }
    if (picked)
        __atomic_store_n(&g_auto_stage, u->choice, __ATOMIC_RELEASE);
    return u;
}

static void buf_drop(rl_upscaler *u, work_buf *b)
{
    if (b->buffer)
        u->vkDestroyBuffer(u->device, b->buffer, NULL);
    if (b->memory)
        u->vkFreeMemory(u->device, b->memory, NULL);
    memset(b, 0, sizeof *b);
}

/** @brief Makes FSR 1's work buffer hold size bytes; false when it cannot (or the one it replaced is still in use). */
static bool work_fits(rl_upscaler *u, rlvk_size size)
{
    if (u->work.size >= size)
        return true;
    if (u->old.buffer)
        return false;
    work_buf b = { 0 };
    rlvk_buffer_create_info bi = {
        .sType = RLVK_ST_BUFFER_CREATE_INFO, .size = size, .usage = RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT
    };
    if (u->vkCreateBuffer(u->device, &bi, NULL, &b.buffer) != RLVK_SUCCESS)
        return false;
    rlvk_memory_requirements req;
    u->vkGetBufferMemoryRequirements(u->device, b.buffer, &req);
    int32_t type = -1;
    for (uint32_t pass = 0; pass < 2 && type < 0; pass++)
        for (uint32_t t = 0; t < u->mem.memoryTypeCount && type < 0; t++)
            if ((req.memoryTypeBits & (1u << t)) &&
                (pass || (u->mem.memoryTypes[t].propertyFlags & RLVK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)))
                type = (int32_t)t;
    rlvk_memory_allocate_info ai = {
        .sType = RLVK_ST_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = (uint32_t)type
    };
    if (type < 0 || u->vkAllocateMemory(u->device, &ai, NULL, &b.memory) != RLVK_SUCCESS ||
        u->vkBindBufferMemory(u->device, b.buffer, b.memory, 0) != RLVK_SUCCESS) {
        buf_drop(u, &b);
        return false;
    }
    b.size = size;
    if (u->held)
        u->old = u->work;
    else
        buf_drop(u, &u->work);
    u->work = b;
    return true;
}

static int32_t mode_of(uint32_t choice)
{
    switch (choice) {
    case RL_UPSCALE_OFF:
        return MODE_COPY;
    case RL_UPSCALE_NEAREST:
        return MODE_NEAREST;
    case RL_UPSCALE_BILINEAR:
    case RL_UPSCALE_SMAA_T2X:
    case RL_UPSCALE_TAA:
        return MODE_BILINEAR;
    case RL_UPSCALE_SHARP_BILINEAR:
        return MODE_SHARP_BILINEAR;
    default:
        return MODE_LANCZOS;
    }
}

static bool rect_inside(const rl_upscale_rect *r, const rl_upscale_image *im)
{
    return r->width && r->height && r->x <= im->width && r->y <= im->height && r->width <= im->width - r->x &&
           r->height <= im->height - r->y;
}

bool rl_upscale_reprojection(const float current[16], const float previous[16], float out[16])
{
    for (int i = 0; i < 16; i++)
        out[i] = i % 5 == 0 ? 1.0f : 0.0f;
    for (int i = 0; i < 16; i++)
        if (!isfinite(current[i]) || !isfinite(previous[i]))
            return false;
    double a[4][8];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 8; c++)
            a[r][c] = c < 4 ? current[r * 4 + c] : (c - 4 == r ? 1.0 : 0.0);
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++)
            if (fabs(a[r][c]) > fabs(a[p][c]))
                p = r;
        if (fabs(a[p][c]) < 1e-12)
            return false;
        for (int k = 0; k < 8 && p != c; k++) {
            double t = a[p][k];
            a[p][k] = a[c][k];
            a[c][k] = t;
        }
        double inv = 1.0 / a[c][c];
        for (int k = 0; k < 8; k++)
            a[c][k] *= inv;
        for (int r = 0; r < 4; r++) {
            if (r == c || a[r][c] == 0.0)
                continue;
            double f = a[r][c];
            for (int k = 0; k < 8; k++)
                a[r][k] -= f * a[c][k];
        }
    }
    float m[16];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            double v = 0.0;
            for (int k = 0; k < 4; k++)
                v += (double)previous[r * 4 + k] * a[k][c + 4];
            if (!isfinite(v) || fabs(v) > 3.4e38)
                return false;
            m[r * 4 + c] = (float)v;
        }
    memcpy(out, m, sizeof m);
    return true;
}

void rl_upscale_unjitter(float m[16], const float ndc[2], bool clip_y_up)
{
    float dy = clip_y_up ? -ndc[1] : ndc[1];
    for (int c = 0; c < 4; c++) {
        m[0 * 4 + c] -= ndc[0] * m[3 * 4 + c];
        m[1 * 4 + c] -= dy * m[3 * 4 + c];
    }
}

bool rl_upscale_object_previous(const float previous[16], const float previous_model[12], const float model[12],
                                float out[16])
{
    memcpy(out, previous, 16 * sizeof(float));
    for (int i = 0; i < 12; i++)
        if (!isfinite(previous_model[i]) || !isfinite(model[i]))
            return false;
    for (int i = 0; i < 16; i++)
        if (!isfinite(previous[i]))
            return false;
    double l[3][3], t[3];
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++)
            l[r][c] = model[r * 4 + c];
        t[r] = model[r * 4 + 3];
    }
    double det = l[0][0] * (l[1][1] * l[2][2] - l[1][2] * l[2][1]) - l[0][1] * (l[1][0] * l[2][2] - l[1][2] * l[2][0]) +
                 l[0][2] * (l[1][0] * l[2][1] - l[1][1] * l[2][0]);
    if (!(fabs(det) > 1e-20))
        return false;
    double inv[4][4] = { { 0 } };
    inv[0][0] = (l[1][1] * l[2][2] - l[1][2] * l[2][1]) / det;
    inv[0][1] = (l[0][2] * l[2][1] - l[0][1] * l[2][2]) / det;
    inv[0][2] = (l[0][1] * l[1][2] - l[0][2] * l[1][1]) / det;
    inv[1][0] = (l[1][2] * l[2][0] - l[1][0] * l[2][2]) / det;
    inv[1][1] = (l[0][0] * l[2][2] - l[0][2] * l[2][0]) / det;
    inv[1][2] = (l[0][2] * l[1][0] - l[0][0] * l[1][2]) / det;
    inv[2][0] = (l[1][0] * l[2][1] - l[1][1] * l[2][0]) / det;
    inv[2][1] = (l[0][1] * l[2][0] - l[0][0] * l[2][1]) / det;
    inv[2][2] = (l[0][0] * l[1][1] - l[0][1] * l[1][0]) / det;
    for (int r = 0; r < 3; r++)
        inv[r][3] = -(inv[r][0] * t[0] + inv[r][1] * t[1] + inv[r][2] * t[2]);
    inv[3][3] = 1.0;
    double pm[4][4] = { { 0 } }, both[4][4];
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 4; c++)
            pm[r][c] = previous_model[r * 4 + c];
    pm[3][3] = 1.0;
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            double v = 0.0;
            for (int k = 0; k < 4; k++)
                v += pm[r][k] * inv[k][c];
            both[r][c] = v;
        }
    float m[16];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            double v = 0.0;
            for (int k = 0; k < 4; k++)
                v += (double)previous[r * 4 + k] * both[k][c];
            if (!isfinite(v) || fabs(v) > 3.4e38)
                return false;
            m[r * 4 + c] = (float)v;
        }
    memcpy(out, m, sizeof m);
    return true;
}

static bool record_choice(rl_upscaler *u, uint64_t cmd, const rl_upscale_inputs *in);

/** @brief Puts the stage and every part of it that exists on the batch slot being recorded; false when it has no pool. */
static bool sync_slot(rl_upscaler *u)
{
    u->held |= 1u << u->slot;
    rl_slot_pools_select(&u->slots, u->slot, &u->pool, &u->used);
    if (!u->pool && new_pool(u) != RLVK_SUCCESS)
        return false;
    rl_fsr2_slot(u->fsr2, u->slot);
    rl_fsr3_slot(u->fsr3, u->slot);
    rl_taa_slot(u->taa, u->slot);
    rl_scenein_slot(u->scene, u->slot);
    return true;
}

/** @brief The camera motion and decode passes on the slot being recorded, made when first asked for; NULL without. */
static rl_scenein *scene_of(rl_upscaler *u)
{
    if (!u->scene && !(u->scene = rl_scenein_new(&u->dev)))
        return NULL;
    u->held |= 1u << u->slot;
    rl_scenein_slot(u->scene, u->slot);
    return u->scene;
}

void rl_upscaler_slot(rl_upscaler *u, uint32_t slot)
{
    if (u)
        u->slot = slot % RL_SLOT_POOLS;
}

bool rl_upscaler_record(rl_upscaler *u, uint64_t cmd, const rl_upscale_inputs *in)
{
    if (!u || !cmd || !in || !in->color.handle || !in->out.handle || !rect_inside(&in->in, &in->color) ||
        !rect_inside(&in->out_rect, &in->out) || !sync_slot(u) || u->used == SETS)
        return false;
    bool motion = in->camera_motion && in->depth.handle && !in->motion.handle && rl_upscale_temporal(u->choice);
    /* External providers share a sampled RGBA16F input for RGB9E5, which has no FFX surface format. */
    bool expand = in->color.format == 123 && (u->choice == RL_UPSCALE_DLSS || u->choice == RL_UPSCALE_FSR4 ||
                                              u->choice == RL_UPSCALE_XESS);
    if (in->color_transfer == RL_UPSCALE_TRANSFER_SRGB)
        expand = true;
    if (!motion && !expand && !rl_scenein_decodes(in)) {
        if (!record_choice(u, cmd, in))
            return false;
        if (u->kind == RL_UPSCALE_IMAGES && in->motion.handle && !in->motion_captured)
            rl_fg_capture(&u->dev, cmd, in);
        return true;
    }
    if (u->kind != RL_UPSCALE_IMAGES)
        return false;
    if (!scene_of(u))
        return false;
    rl_upscale_inputs staged;
    rl_upscale_inputs ask = *in;
    ask.camera_motion = motion || (in->camera_motion && in->motion.handle);
    if (!rl_scenein_before(u->scene, cmd, &ask, &staged, expand))
        return false;
    if (!record_choice(u, cmd, &staged) || !rl_scenein_after(u->scene, cmd, in))
        return false;
    if (staged.motion.handle && !staged.motion_captured) {
        /* The field maps onto the game's output (in's), not the decode pass's own picture. */
        staged.out = in->out;
        staged.out_rect = in->out_rect;
        rl_fg_capture(&u->dev, cmd, &staged);
    }
    return true;
}

static bool record_choice(rl_upscaler *u, uint64_t cmd, const rl_upscale_inputs *in)
{
    if (!rect_inside(&in->out_rect, &in->out) || !u->pool || u->used == SETS)
        return false;
#ifdef RL_HAS_METALFX
    if (u->metal && rl_metalfx_scale(u->metal, cmd, in, u->slot)) {
        u->used++;
        return recorded(u, u->choice, true);
    }
#endif
    if ((u->choice == RL_UPSCALE_XESS || u->choice == RL_UPSCALE_FSR4) && in->depth.handle && in->motion.handle) {
        char why[256] = "missing Vulkan image or format";
        rl_vendor_result result = RL_VENDOR_FAILED;
        const rl_upscale_image *images[] = { &in->color, &in->depth, &in->motion, &in->out, &in->exposure, &in->reactive };
        bool valid = true;
        for (size_t i = 0; i < 6; i++)
            if (images[i]->handle && (!images[i]->image || !images[i]->format || (i != 3 && images[i]->image == in->out.image)))
                valid = false;
        if (valid)
            result = u->choice == RL_UPSCALE_XESS ? rl_xess_record(&u->vendor, &u->xe, cmd, in, why, sizeof why)
                                                  : rl_fsr4_record(&u->vendor, &u->amd, cmd, in, why, sizeof why);
        if (result == RL_VENDOR_RETRY)
            return false; /* The caller drains its command buffer, retires the context and retries. */
        if (result == RL_VENDOR_OK) {
            if (u->recorded != u->choice)
                rl_log(RL_LOG_INFO, "upscale", "recorded %s on the game's Vulkan device", g_names[u->choice]);
            return recorded(u, u->choice, true);
        }
        rl_vendor_status(u->choice == RL_UPSCALE_XESS ? RL_VENDOR_XESS : RL_VENDOR_FSR4, 0, why);
        u->fsr2 = rl_fsr2_new(&u->dev, false);
        rl_fsr2_slot(u->fsr2, u->slot);
        rl_log(RL_LOG_WARN, "upscale", "%s: %s; using %s", g_names[u->choice], why, u->fsr2 ? "fsr2" : "fsr1");
        u->choice = u->fsr2 ? RL_UPSCALE_FSR2 : RL_UPSCALE_FSR1;
    }
    if (u->dlss && rl_dlss_takes(in))
        return recorded(u, RL_UPSCALE_DLSS, rl_dlss_record(u->dlss, cmd, in));
    if (u->fsr2 && rl_fsr2_takes(in))
        return recorded(u, u->choice, rl_fsr2_record(u->fsr2, cmd, in));
    if (u->fsr3 && rl_fsr3_takes(in))
        return recorded(u, RL_UPSCALE_FSR3, rl_fsr3_record(u->fsr3, cmd, in));
    if (u->taa && rl_taa_takes(u->taa, in))
        return recorded(u, u->choice, rl_taa_record(u->taa, cmd, in));
    bool fsr = is_fsr1(u);
    if (fsr && !work_fits(u, (rlvk_size)in->out_rect.width * in->out_rect.height * 8))
        return false;
    rlvk_handle set = u->sets[u->slots.cur][u->used++];
    rlvk_write_descriptor_set wr[3];
    rlvk_descriptor_buffer_info bi[3];
    rlvk_descriptor_image_info ii[2];
    for (uint32_t i = 0; i < 2; i++) {
        uint64_t h = i ? in->out.handle : in->color.handle;
        wr[i] = (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                                             .dstSet = set,
                                             .dstBinding = i ? (fsr ? 2 : 1) : 0,
                                             .descriptorCount = 1 };
        if (u->kind == RL_UPSCALE_BUFFERS) {
            bi[i] = (rlvk_descriptor_buffer_info){ .buffer = h, .range = ~(rlvk_size)0 };
            wr[i].descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            wr[i].pBufferInfo = &bi[i];
        } else {
            ii[i] = (rlvk_descriptor_image_info){ .sampler = i ? 0 : u->sampler,
                                                   .imageView = h,
                                                   .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL };
            wr[i].descriptorType = i ? RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE : RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            wr[i].pImageInfo = &ii[i];
        }
    }
    if (fsr) {
        bi[2] = (rlvk_descriptor_buffer_info){ .buffer = u->work.buffer, .range = ~(rlvk_size)0 };
        wr[2] = (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                                             .dstSet = set,
                                             .dstBinding = 1,
                                             .descriptorCount = 1,
                                             .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                             .pBufferInfo = &bi[2] };
    }
    u->vkUpdateDescriptorSets(u->device, fsr ? 3 : 2, wr, 0, NULL);
    int32_t src[4] = { (int32_t)in->in.x, (int32_t)in->in.y, (int32_t)in->in.width, (int32_t)in->in.height };
    int32_t dst[4] = { (int32_t)in->out_rect.x, (int32_t)in->out_rect.y, (int32_t)in->out_rect.width,
                       (int32_t)in->out_rect.height };
    int32_t pitch[4] = { (int32_t)in->color.width, (int32_t)in->color.height, (int32_t)in->out.width,
                         (int32_t)in->out.height };
    uint32_t gx = (in->out_rect.width + GROUP - 1) / GROUP, gy = (in->out_rect.height + GROUP - 1) / GROUP;
    bool nis = is_nis(u);
    float nis_step[2], nis_ratio[2];
    rl_upscale_steps(&in->in, &in->out_rect, nis_step, nis_ratio);
    if (nis) {
        nis = nis_step[0] >= NIS_MIN_STEP - 1e-4f && nis_step[0] <= 1.0f + 1e-4f && nis_step[1] >= NIS_MIN_STEP - 1e-4f &&
              nis_step[1] <= 1.0f + 1e-4f;
        static bool logged;
        if (!nis && !__atomic_exchange_n(&logged, true, __ATOMIC_RELAXED)) {
            rl_log(RL_LOG_INFO, "upscale", "nis scales 1x to 2x only; this picture scales %.3fx by %.3fx, so Lanczos runs",
                   (double)nis_ratio[0], (double)nis_ratio[1]);
        }
    }
    u->vkCmdBindPipeline(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, is_nis(u) && !nis ? u->pipe_lanczos : u->pipe);
    u->vkCmdBindDescriptorSets(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, u->layout, 0, 1, &set, 0, NULL);
    if (!fsr) {
        nis_params np = { .base = { .mode = mode_of(u->choice),
                                    .lobes = LANCZOS_LOBES,
                                    .offset = { in->jitter[0], in->jitter[1] } },
                          .sharp = in->sharpness > 0.0f ? in->sharpness : NIS_DEFAULT_SHARPNESS };
        rl_upscale_steps(&in->in, &in->out_rect, np.base.step, np.base.ratio);
        memcpy(np.base.src, src, sizeof src);
        memcpy(np.base.dst, dst, sizeof dst);
        memcpy(np.base.src_pitch, pitch, sizeof np.base.src_pitch);
        memcpy(np.base.dst_pitch, pitch + 2, sizeof np.base.dst_pitch);
        u->vkCmdPushConstants(cmd, u->layout, RLVK_SHADER_STAGE_COMPUTE_BIT, 0,
                              is_nis(u) ? sizeof np : sizeof np.base, &np);
        if (nis)
            u->vkCmdDispatch(cmd, (in->out_rect.width + NIS_BLOCK_W - 1) / NIS_BLOCK_W,
                             (in->out_rect.height + NIS_BLOCK_H - 1) / NIS_BLOCK_H, 1);
        else
            u->vkCmdDispatch(cmd, gx, gy, 1);
        return recorded(u, is_nis(u) && !nis ? RL_UPSCALE_LANCZOS : rl_upscale_spatial(u->choice), true);
    }
    fsr_params pc = { .stops = in->sharpness > 0.0f ? 2.0f * (1.0f - (in->sharpness < 1.0f ? in->sharpness : 1.0f))
                                                    : FSR1_DEFAULT_STOPS,
                      .offset = { in->jitter[0], in->jitter[1] } };
    memcpy(pc.src, src, sizeof src);
    memcpy(pc.dst, dst, sizeof dst);
    memcpy(pc.src_pitch, pitch, sizeof pc.src_pitch);
    memcpy(pc.dst_pitch, pitch + 2, sizeof pc.dst_pitch);
    for (int32_t pass = 0; pass < 2; pass++) {
        pc.pass = pass;
        u->vkCmdPushConstants(cmd, u->layout, RLVK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        u->vkCmdDispatch(cmd, gx, gy, 1);
        if (!pass) {
            rlvk_memory_barrier mb = { .sType = RLVK_ST_MEMORY_BARRIER,
                                       .srcAccessMask = RLVK_ACCESS_SHADER_WRITE_BIT,
                                       .dstAccessMask = RLVK_ACCESS_SHADER_READ_BIT };
            u->vkCmdPipelineBarrier(cmd, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                    0, 1, &mb, 0, NULL, 0, NULL);
        }
    }
    return recorded(u, RL_UPSCALE_FSR1, true);
}

bool rl_sceneup_save_ui(rl_upscaler *u, uint64_t cmd, const rl_upscale_image *guest, rl_upscale_rect crop)
{
    if (!u || !cmd || !guest || !guest->image || !guest->handle || guest->format != RLVK_FORMAT_R8G8B8A8_UNORM ||
        !rect_inside(&crop, guest) || u->kind != RL_UPSCALE_IMAGES)
        return false;
    return scene_of(u) && rl_scenein_save_ui(u->scene, cmd, guest, crop);
}

bool rl_sceneup_finish(rl_upscaler *u, uint64_t cmd, const rl_upscale_image *native, const rl_upscale_image *guest)
{
    if (!u || !cmd || !native || !native->handle || native->format != RLVK_FORMAT_R8G8B8A8_UNORM ||
        !native->width || !native->height || u->kind != RL_UPSCALE_IMAGES)
        return false;
    return scene_of(u) && rl_scenein_finish(u->scene, cmd, native, guest);
}

void rl_upscaler_retire_slot(rl_upscaler *u, uint32_t slot)
{
    if (!u)
        return;
    bool unused;
    rl_slot_pools_reap(&u->slots, slot, &u->pool, &u->used, &unused);
    u->held &= ~(1u << (slot % RL_SLOT_POOLS));
#ifdef RL_HAS_METALFX
    rl_metalfx_retire_slot(u->metal, slot % RL_SLOT_POOLS);
#endif
    rl_fsr2_retire_slot(u->fsr2, slot);
    rl_fsr3_retire_slot(u->fsr3, slot);
    rl_taa_retire_slot(u->taa, slot);
    rl_scenein_retire_slot(u->scene, slot);
    if (!u->held) {
        buf_drop(u, &u->old);
        rl_dlss_retire(u->dlss);
        rl_vendor_retire(&u->vendor);
    }
}

void rl_upscaler_retire(rl_upscaler *u)
{
    for (uint32_t slot = 0; slot < RL_SLOT_POOLS; slot++) {
        rl_upscaler_retire_slot(u, slot);
        rl_fg_capture_retire_slot(slot);
    }
}

void rl_upscaler_free(rl_upscaler *u)
{
    if (!u)
        return;
    if (u->fallback)
        atomic_fetch_sub(&g_replacements[u->fallback], 1);
    rl_fsr2_free(u->fsr2);
    rl_fsr3_free(u->fsr3);
    rl_taa_free(u->taa);
    rl_dlss_free(u->dlss);
#ifdef RL_HAS_METALFX
    rl_metalfx_free(u->metal);
#endif
    rl_vendor_drop(&u->vendor);
    rl_scenein_free(u->scene);
    buf_drop(u, &u->old);
    buf_drop(u, &u->work);
    if (u->sampler)
        u->vkDestroySampler(u->device, u->sampler, NULL);
    for (uint64_t pool; (pool = rl_slot_pools_drain(&u->slots, &u->pool)) != 0;)
        u->vkDestroyDescriptorPool(u->device, pool, NULL);
    if (u->pipe)
        u->vkDestroyPipeline(u->device, u->pipe, NULL);
    if (u->pipe_lanczos)
        u->vkDestroyPipeline(u->device, u->pipe_lanczos, NULL);
    if (u->layout)
        u->vkDestroyPipelineLayout(u->device, u->layout, NULL);
    if (u->set_layout)
        u->vkDestroyDescriptorSetLayout(u->device, u->set_layout, NULL);
    free(u);
}
