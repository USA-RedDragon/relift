/**
 * @file taa.c
 * @brief relift's plain temporal upscaler (shaders/taa.comp) for the upscaler stage: one pass per frame over the
 * display, a history image in and one out, swapped each frame, then AMD's RCAS sharpening (shaders/taa_rcas.comp)
 * over the new history at the strength picture.taa_sharpness gives (none at 0).
 * SMAA T2x reuses the same history and motion convention but runs edge detection and weight calculation before
 * the neighbourhood/resolve pass, without RCAS. Only the unaccumulated neighbourhood result goes into history.
 * SGSR 2 converts colour and motion/depth at render size, then resolves to the display and history.
 */
#include "taa.h"

#include "core.h"
#include "ffx.h"
#include "post_data.h"
#include "smaa.h"
#include "slotpool.h"

#include <relift/settings.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define RECORDS 32u
#define CB_STRIDE 256u
#define LUT_OFFSET (CB_STRIDE * RECORDS * RL_SLOT_POOLS)
#define LUT_BYTES (sizeof rl_post_smaa_area + sizeof rl_post_smaa_search)
#define MIN_ALPHA 0.08f
#define VARIANCE_GAMMA 1.25f

/** @brief taa.comp's Params, std140. */
typedef struct cb_taa {
    int32_t render[2], display[2];
    float jitter[2], motion_scale[2], motion_jitter[2];
    float min_alpha, variance_gamma;
    int32_t flags;
    float stops;
    union { int32_t phase; float exposure; };
    float threshold;
    int32_t steps, diag_steps, corner;
} cb_taa;

enum { F_RESET = 1, F_HDR = 2, F_INVERTED = 4, F_MOTION_DISPLAY = 8, F_SHARPEN = 16 };

/** @brief taa_rcas.comp's descriptors: the history TAA wrote, the output, the parameters. */
static const rl_ffx_bind g_rcas_binds[] = {
    { 0, 3, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    { 0, 5, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
    { 0, 7, RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER },
};

static const rl_ffx_bind g_binds[] = {
    { 0, 0, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE }, { 0, 1, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    { 0, 2, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE }, { 0, 3, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    { 0, 4, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE }, { 0, 5, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
    { 0, 6, RLVK_DESCRIPTOR_TYPE_SAMPLER },       { 0, 7, RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER },
    { 0, 8, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE }, { 0, 9, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
    { 0, 10, RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER },
};

struct rl_taa {
    rl_ffx_vk vk;
    rl_ffx_pipeline pipe, rcas, edges, weights, weights_fast, convert;
    bool t2x, uploaded, sgsr2;
    float previous_exposure;
    rl_slot_pools slots;
    int32_t phase;
    rlvk_handle sampler, pool, cb, cb_memory;
    /** @brief First two are the ping-pong history, then T2x or SGSR 2 scratch. */
    rl_ffx_image images[4];
    uint32_t display[2], used, parity;
    bool fresh, first, pending;
    float previous_jitter[2];
};

static bool failed(rl_taa *t, const char *what, rlvk_result r)
{
    rl_log(RL_LOG_WARN, "upscale", "%s did not start: %s failed (VkResult %d)", t->t2x ? "SMAA T2x" : t->sgsr2 ? "SGSR 2" : "TAA", what, (int)r);
    rl_taa_free(t);
    return false;
}

/** @brief All three SMAA dispatches use a single compatible descriptor set. */
static bool t2x_pipe(rl_taa *t, const uint32_t *code, uint32_t size, rl_ffx_pipeline *pipe)
{
    return rl_ffx_pipeline_new(&t->vk, code, size, g_binds, sizeof g_binds / sizeof g_binds[0], 0, NULL, 0,
                               t->sampler, pipe);
}

/** @brief Makes the current slot's descriptor pool. */
static rlvk_result new_pool(rl_taa *t)
{
    rlvk_descriptor_pool_size ps[5] = {
        { RLVK_DESCRIPTOR_TYPE_SAMPLER, RECORDS * 2 },
        { RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, RECORDS * 8 },
        { RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, RECORDS * 4 },
        { RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, RECORDS * 2 },
        { RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, RECORDS },
    };
    rlvk_descriptor_pool_create_info dp = {
        .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = RECORDS * 2, .poolSizeCount = t->t2x ? 5 : 4, .pPoolSizes = ps
    };
    return t->vk.vkCreateDescriptorPool(t->vk.device, &dp, NULL, &t->pool);
}

rl_taa *rl_taa_new(const rl_post_device *d, uint32_t choice)
{
    bool t2x = choice == RL_UPSCALE_SMAA_T2X;
    if (!d || !d->device || !d->get_device_proc_addr)
        return NULL;
    rl_taa *t = calloc(1, sizeof *t);
    if (!t)
        return NULL;
    t->t2x = t2x;
    t->sgsr2 = choice == RL_UPSCALE_SGSR2;
    if (!rl_ffx_vk_load(&t->vk, d, rl_upscale_name(choice))) {
        rl_taa_free(t);
        return NULL;
    }
    rlvk_sampler_create_info si = {
        .sType = RLVK_ST_SAMPLER_CREATE_INFO,
        .magFilter = RLVK_FILTER_LINEAR,
        .minFilter = RLVK_FILTER_LINEAR,
        .addressModeU = RLVK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = RLVK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = RLVK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .maxAnisotropy = 1.0f,
    };
    rlvk_result r = t->vk.vkCreateSampler(t->vk.device, &si, NULL, &t->sampler);
    if (r != RLVK_SUCCESS)
        return failed(t, "vkCreateSampler", r), NULL;
    if (t2x) {
        if (!t2x_pipe(t, rl_post_spv_t2x_edges, sizeof rl_post_spv_t2x_edges, &t->edges) ||
            !t2x_pipe(t, rl_post_spv_t2x_weights, sizeof rl_post_spv_t2x_weights, &t->weights) ||
            !t2x_pipe(t, rl_post_spv_t2x_weights_fast, sizeof rl_post_spv_t2x_weights_fast, &t->weights_fast) ||
            !t2x_pipe(t, rl_post_spv_t2x_resolve, sizeof rl_post_spv_t2x_resolve, &t->pipe))
            return failed(t, "the temporal SMAA pipelines", 0), NULL;
    } else if (t->sgsr2) {
        if (!rl_ffx_pipeline_new(&t->vk, rl_post_spv_sgsr2_convert, sizeof rl_post_spv_sgsr2_convert, g_binds,
                                 8, 0, NULL, 0, t->sampler, &t->convert) ||
            !rl_ffx_pipeline_new(&t->vk, rl_post_spv_sgsr2_upscale, sizeof rl_post_spv_sgsr2_upscale, g_binds,
                                 8, 0, NULL, 0, t->sampler, &t->pipe))
            return failed(t, "the SGSR 2 pipelines", 0), NULL;
    } else {
        if (!rl_ffx_pipeline_new(&t->vk, rl_post_spv_taa, sizeof rl_post_spv_taa, g_binds, 8, 0, NULL, 0,
                                 t->sampler, &t->pipe))
            return failed(t, "the pipeline", 0), NULL;
        if (!rl_ffx_pipeline_new(&t->vk, rl_post_spv_taa_rcas, sizeof rl_post_spv_taa_rcas, g_rcas_binds,
                                 sizeof g_rcas_binds / sizeof g_rcas_binds[0], 0, NULL, 0, 0, &t->rcas))
            return failed(t, "the sharpening pipeline", 0), NULL;
    }
    if ((r = new_pool(t)) != RLVK_SUCCESS)
        return failed(t, "vkCreateDescriptorPool", r), NULL;
    rlvk_buffer_create_info bi = { .sType = RLVK_ST_BUFFER_CREATE_INFO,
                                   .size = LUT_OFFSET + (t2x ? LUT_BYTES : 0),
                                   .usage = RLVK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | RLVK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                            (t2x ? RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT : 0) };
    if ((r = t->vk.vkCreateBuffer(t->vk.device, &bi, NULL, &t->cb)) != RLVK_SUCCESS)
        return failed(t, "vkCreateBuffer", r), NULL;
    rlvk_memory_requirements req;
    t->vk.vkGetBufferMemoryRequirements(t->vk.device, t->cb, &req);
    if (!rl_ffx_bind_memory(&t->vk, &req, &t->cb_memory) ||
        t->vk.vkBindBufferMemory(t->vk.device, t->cb, t->cb_memory, 0) != RLVK_SUCCESS)
        return failed(t, "the constant buffer's memory", 0), NULL;
    t->first = true;
    return t;
}

bool rl_taa_takes(rl_taa *t, const rl_upscale_inputs *in)
{
    bool ok = (t->t2x || in->depth.handle) && in->motion.handle && !in->in.x && !in->in.y && !in->out_rect.x &&
              !in->out_rect.y && in->in.width <= in->out_rect.width && in->in.height <= in->out_rect.height;
    if (!ok)
        t->first = true;
    return ok;
}

static void free_images(rl_taa *t)
{
    for (int i = 0; i < 4; i++)
        rl_ffx_image_free(&t->vk, &t->images[i]);
}

static bool make_history(rl_taa *t, uint32_t w, uint32_t h)
{
    free_images(t);
    t->display[0] = w;
    t->display[1] = h;
    for (int i = 0; i < (t->t2x || t->sgsr2 ? 4 : 2); i++) {
        int32_t format = i < 2 ? RLVK_FORMAT_R16G16B16A16_SFLOAT : RLVK_FORMAT_R8G8B8A8_UNORM;
        if (t->sgsr2)
            format = i == 3 ? RLVK_FORMAT_R32_UINT : RLVK_FORMAT_R16G16B16A16_SFLOAT;
        if (!rl_ffx_image_new(&t->vk, format, w, h, 1, &t->images[i]))
            return false;
    }
    t->fresh = true;
    t->first = true;
    return true;
}

bool rl_taa_record(rl_taa *t, uint64_t cmd, const rl_upscale_inputs *in)
{
    if (!t || !cmd || !rl_taa_takes(t, in) || !in->color.handle || !in->out.handle || !t->pool || t->used == RECORDS)
        return false;
    uint32_t dw = in->out_rect.width, dh = in->out_rect.height;
    if (!t->images[0].image || t->display[0] != dw || t->display[1] != dh) {
        if (t->pending)
            return false;
        if (!make_history(t, dw, dh)) {
            free_images(t);
            return false;
        }
    }
    double sharp = t->t2x || t->sgsr2 ? 0.0 : rl_setting_float("picture.taa_sharpness");
    bool sharpen = sharp > 0.0;
    rlvk_handle set = 0, rset = 0;
    rlvk_descriptor_set_allocate_info da = { .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
                                             .descriptorPool = t->pool,
                                             .descriptorSetCount = 1,
                                             .pSetLayouts = &t->pipe.set_layout };
    if (t->vk.vkAllocateDescriptorSets(t->vk.device, &da, &set) != RLVK_SUCCESS)
        return false;
    da.pSetLayouts = t->sgsr2 ? &t->convert.set_layout : &t->rcas.set_layout;
    if ((sharpen || t->sgsr2) && t->vk.vkAllocateDescriptorSets(t->vk.device, &da, &rset) != RLVK_SUCCESS)
        return false;
    bool odd = t->parity & 1;
    rlvk_handle views[6] = { in->color.handle, t->t2x ? in->color.handle : in->depth.handle, in->motion.handle, t->images[odd].view,
                             t->images[!odd].view, in->out.handle };
    rlvk_descriptor_image_info ii[8];
    rlvk_write_descriptor_set wr[10];
    for (uint32_t i = 0; i < 6; i++) {
        ii[i] = (rlvk_descriptor_image_info){ .imageView = views[i], .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL };
        wr[i] = (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                                             .dstSet = set,
                                             .dstBinding = i,
                                             .descriptorCount = 1,
                                             .descriptorType = (int32_t)g_binds[i].type,
                                             .pImageInfo = &ii[i] };
    }
    uint32_t off = (t->slots.cur * RECORDS + t->used) * CB_STRIDE;
    rlvk_descriptor_buffer_info bi = { .buffer = t->cb, .offset = off, .range = sizeof(cb_taa) };
    wr[6] = (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                                         .dstSet = set,
                                         .dstBinding = 7,
                                         .descriptorCount = 1,
                                         .descriptorType = RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                         .pBufferInfo = &bi };
    if (t->sgsr2) {
        for (int i = 0; i < 7; i++)
            wr[i].dstSet = rset;
        for (int i = 0; i < 2; i++)
            ii[i + 4].imageView = t->images[2 + i].view;
        t->vk.vkUpdateDescriptorSets(t->vk.device, 7, wr, 0, NULL);
        for (int i = 0; i < 7; i++)
            wr[i].dstSet = set;
        for (int i = 0; i < 2; i++) {
            ii[i].imageView = t->images[2 + i].view;
            ii[i + 4].imageView = views[i + 4];
        }
    }
    rlvk_descriptor_buffer_info lut = { .buffer = t->cb, .offset = LUT_OFFSET, .range = LUT_BYTES };
    if (t->t2x) {
        for (int i = 0; i < 2; i++) {
            ii[6 + i] = (rlvk_descriptor_image_info){ .imageView = t->images[2 + i].view,
                                                      .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL };
            wr[7 + i] = wr[4];
            wr[7 + i].dstBinding = 8 + i;
            wr[7 + i].pImageInfo = &ii[6 + i];
        }
        wr[9] = wr[6];
        wr[9].dstBinding = 10;
        wr[9].descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        wr[9].pBufferInfo = &lut;
    }
    t->vk.vkUpdateDescriptorSets(t->vk.device, t->t2x ? 10 : 7, wr, 0, NULL);
    if (sharpen) {
        rlvk_write_descriptor_set rw3[3] = { wr[4], wr[5], wr[6] };
        rlvk_descriptor_image_info hist = { .imageView = t->images[!odd].view,
                                            .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL };
        rw3[0].dstBinding = 3;
        rw3[0].descriptorType = RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        rw3[0].pImageInfo = &hist;
        for (int i = 0; i < 3; i++)
            rw3[i].dstSet = rset;
        t->vk.vkUpdateDescriptorSets(t->vk.device, 3, rw3, 0, NULL);
    }
    t->used++;
    t->pending = true;
    bool reset = in->reset || t->first;
    float rw = (float)in->in.width, rh = (float)in->in.height;
    float tw = in->motion_display_size ? (float)dw : rw, th = in->motion_display_size ? (float)dh : rh;
    cb_taa c = {
        .render = { (int32_t)in->in.width, (int32_t)in->in.height },
        .display = { (int32_t)dw, (int32_t)dh },
        .jitter = { in->jitter[0], in->jitter[1] },
        .motion_scale = { in->motion_scale[0] / tw, in->motion_scale[1] / th },
        .min_alpha = MIN_ALPHA,
        .variance_gamma = VARIANCE_GAMMA,
        .flags = (reset ? F_RESET : 0) | (in->hdr ? F_HDR : 0) | (in->depth_inverted ? F_INVERTED : 0) |
                 (in->motion_display_size ? F_MOTION_DISPLAY : 0) | (sharpen ? F_SHARPEN : 0),
        .stops = 2.0f * (1.0f - (float)(sharp < 1.0 ? sharp : 1.0)),
    };
    if (t->sgsr2) {
        float exposure = in->pre_exposure > 0.0f ? in->pre_exposure : 1.0f;
        c.exposure = reset ? 1.0f : t->previous_exposure / exposure;
        t->previous_exposure = exposure;
    }
    uint32_t quality = 0;
    if (t->t2x) {
        quality = rl_setting_enum("picture.aa_quality");
        if (quality > 3)
            quality = 2;
        float x = in->jitter[0], y = in->jitter[1];
        float sample = x + y >= 0 ? 0.25f : -0.25f;
        bool pair = fabsf(x - sample) < 0.001f && fabsf(y - sample) < 0.001f;
        t->phase = reset || pair ? (sample > 0 ? 1 : 2) : 3 - t->phase;
        c.phase = t->phase;
        c.threshold = g_smaa[quality].threshold;
        c.steps = g_smaa[quality].steps;
        c.diag_steps = g_smaa[quality].diag_steps;
        c.corner = g_smaa[quality].corner;
    }
    if (in->motion_jittered && !reset) {
        c.motion_jitter[0] = (t->previous_jitter[0] - in->jitter[0]) / tw;
        c.motion_jitter[1] = (t->previous_jitter[1] - in->jitter[1]) / th;
    }
    t->previous_jitter[0] = in->jitter[0];
    t->previous_jitter[1] = in->jitter[1];
    const uint32_t cs = RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, xfer = RLVK_PIPELINE_STAGE_TRANSFER_BIT;
    const uint32_t rw_access = RLVK_ACCESS_SHADER_READ_BIT | RLVK_ACCESS_SHADER_WRITE_BIT;
    if (t->fresh) {
        rlvk_image_memory_barrier ib[4];
        uint32_t n = t->t2x || t->sgsr2 ? 4 : 2;
        for (uint32_t i = 0; i < n; i++)
            ib[i] = (rlvk_image_memory_barrier){ .sType = RLVK_ST_IMAGE_MEMORY_BARRIER,
                                                 .dstAccessMask = RLVK_ACCESS_TRANSFER_WRITE_BIT | rw_access,
                                                 .oldLayout = RLVK_IMAGE_LAYOUT_UNDEFINED,
                                                 .newLayout = RLVK_IMAGE_LAYOUT_GENERAL,
                                                 .srcQueueFamilyIndex = (uint32_t)RLVK_QUEUE_FAMILY_IGNORED,
                                                 .dstQueueFamilyIndex = (uint32_t)RLVK_QUEUE_FAMILY_IGNORED,
                                                 .image = t->images[i].image,
                                                 .subresourceRange = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
        t->vk.vkCmdPipelineBarrier(cmd, cs | xfer, cs | xfer, 0, 0, NULL, 0, NULL, n, ib);
        for (int i = 0; i < 2; i++)
            rl_ffx_clear(&t->vk, cmd, t->images[i].image, 0.0f, 0.0f);
        t->fresh = false;
    }
    if (t->t2x && !t->uploaded) {
        for (uint32_t i = 0; i < sizeof rl_post_smaa_area; i += 65536) {
            uint32_t left = sizeof rl_post_smaa_area - i;
            t->vk.vkCmdUpdateBuffer(cmd, t->cb, LUT_OFFSET + i, left < 65536 ? left : 65536, rl_post_smaa_area + i);
        }
        t->vk.vkCmdUpdateBuffer(cmd, t->cb, LUT_OFFSET + sizeof rl_post_smaa_area, sizeof rl_post_smaa_search,
                                rl_post_smaa_search);
        t->uploaded = true;
    }
    t->first = false;
    t->vk.vkCmdUpdateBuffer(cmd, t->cb, off, sizeof c, &c);
    rl_ffx_barrier(&t->vk, cmd, cs | xfer, rw_access | RLVK_ACCESS_TRANSFER_WRITE_BIT, cs,
                   rw_access | RLVK_ACCESS_UNIFORM_READ_BIT);
    if (t->sgsr2) {
        t->vk.vkCmdBindPipeline(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, t->convert.pipe);
        t->vk.vkCmdBindDescriptorSets(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, t->convert.layout, 0, 1, &rset, 0, NULL);
        t->vk.vkCmdDispatch(cmd, (in->in.width + 7) / 8, (in->in.height + 7) / 8, 1);
        rl_ffx_barrier(&t->vk, cmd, cs, rw_access, cs, rw_access);
    }
    t->vk.vkCmdBindDescriptorSets(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, t->pipe.layout, 0, 1, &set, 0, NULL);
    if (t->t2x) {
        rlvk_handle weights = g_smaa[quality].fast ? t->weights_fast.pipe : t->weights.pipe;
        t->vk.vkCmdBindPipeline(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, t->edges.pipe);
        t->vk.vkCmdDispatch(cmd, (dw + 7) / 8, (dh + 7) / 8, 1);
        rl_ffx_barrier(&t->vk, cmd, cs, rw_access, cs, rw_access);
        t->vk.vkCmdBindPipeline(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, weights);
        t->vk.vkCmdDispatch(cmd, (dw + 7) / 8, (dh + 7) / 8, 1);
        rl_ffx_barrier(&t->vk, cmd, cs, rw_access, cs, rw_access);
    }
    t->vk.vkCmdBindPipeline(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, t->pipe.pipe);
    t->vk.vkCmdDispatch(cmd, (dw + 7) / 8, (dh + 7) / 8, 1);
    if (sharpen) {
        rl_ffx_barrier(&t->vk, cmd, cs, rw_access, cs, rw_access);
        t->vk.vkCmdBindPipeline(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, t->rcas.pipe);
        t->vk.vkCmdBindDescriptorSets(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, t->rcas.layout, 0, 1, &rset, 0, NULL);
        t->vk.vkCmdDispatch(cmd, (dw + 7) / 8, (dh + 7) / 8, 1);
    }
    t->parity++;
    return true;
}

void rl_taa_slot(rl_taa *t, uint32_t slot)
{
    if (!t)
        return;
    rl_slot_pools_select(&t->slots, slot, &t->pool, &t->used);
    if (!t->pool)
        new_pool(t);
}

void rl_taa_retire_slot(rl_taa *t, uint32_t slot)
{
    if (!t)
        return;
    bool idle;
    uint64_t pool = rl_slot_pools_reap(&t->slots, slot, &t->pool, &t->used, &idle);
    if (pool)
        t->vk.vkResetDescriptorPool(t->vk.device, pool, 0);
    if (idle) {
        t->pending = false;
    }
}

void rl_taa_retire(rl_taa *t)
{
    for (uint32_t slot = 0; slot < RL_SLOT_POOLS; slot++)
        rl_taa_retire_slot(t, slot);
}

void rl_taa_free(rl_taa *t)
{
    if (!t)
        return;
    if (t->vk.vkDestroyImageView) {
        free_images(t);
        rl_ffx_pipeline_free(&t->vk, &t->convert);
        rl_ffx_pipeline_free(&t->vk, &t->edges);
        rl_ffx_pipeline_free(&t->vk, &t->weights);
        rl_ffx_pipeline_free(&t->vk, &t->weights_fast);
        rl_ffx_pipeline_free(&t->vk, &t->pipe);
        rl_ffx_pipeline_free(&t->vk, &t->rcas);
        if (t->cb)
            t->vk.vkDestroyBuffer(t->vk.device, t->cb, NULL);
        if (t->cb_memory)
            t->vk.vkFreeMemory(t->vk.device, t->cb_memory, NULL);
        for (uint64_t pool; (pool = rl_slot_pools_drain(&t->slots, &t->pool)) != 0;)
            t->vk.vkDestroyDescriptorPool(t->vk.device, pool, NULL);
        if (t->sampler)
            t->vk.vkDestroySampler(t->vk.device, t->sampler, NULL);
    }
    free(t);
}
