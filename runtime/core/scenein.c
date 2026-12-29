/**
 * @file scenein.c
 * @brief The camera's motion vectors and the decoded output for games without an upscaler of their own (scenein.h):
 * two compute passes, a motion image at the render size and a picture at the output rectangle's size, each made
 * again when a frame needs it larger.
 */
#include "scenein.h"

#include "core.h"
#include "post_data.h"
#include "slotpool.h"

#include <relift/framegen.h>

#include <stdlib.h>
#include <string.h>

#define RECORDS 32u
#define CB_STRIDE 256u

/** @brief cammotion.comp's Params, std140. */
typedef struct cb_motion {
    float reproject[16];
    int32_t origin[2], size[2];
    float jitter[2];
    int32_t flags, pad;
    int32_t dsize[2];
} cb_motion;

/** @brief decode.comp's Params, std140. */
typedef struct cb_decode {
    int32_t origin[2], size[2];
    uint32_t transfer;
    float detail;
    uint32_t tile;
} cb_decode;

enum { F_PREVIOUS = 1, F_Y_UP = 2, F_DEPTH_MINUS_ONE = 4, F_RESAMPLE = 8, F_GEOMETRY = 16 };

static const rl_ffx_bind g_motion_binds[] = {
    { 0, 0, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    { 0, 1, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
    { 0, 2, RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER },
    { 0, 3, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
    { 0, 4, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
};
static const rl_ffx_bind g_decode_binds[] = {
    { 0, 0, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    { 0, 1, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
    { 0, 2, RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER },
};

static rl_scenein_motion_hook g_hook;
static void *g_hook_user;

void rl_scenein_set_motion_hook(rl_scenein_motion_hook hook, void *user)
{
    g_hook = hook;
    g_hook_user = user;
}

struct rl_scenein {
    rl_ffx_vk vk;
    rl_ffx_pipeline motion_pipe, decode_pipe, finish_pipe, diff_pipe;
    rl_ffx_image before_ui;
    uint32_t ui_size[2];
    rl_upscale_rect crop;
    rlvk_handle saved_guest;
    rlvk_handle pool, cb, cb_memory;
    rl_slot_pools slots;
    rl_ffx_image motion, picture, color, depth;
    uint32_t motion_size[2], picture_size[2], color_size[2], depth_size[2], used;
    bool pending, motion_fresh, picture_fresh, color_fresh, depth_fresh;
};

static rl_scenein *failed(rl_scenein *s, const char *what, rlvk_result r)
{
    rl_log(RL_LOG_WARN, "upscale", "the camera motion pass did not start: %s failed (VkResult %d)", what, (int)r);
    rl_scenein_free(s);
    return NULL;
}

/** @brief Makes the current slot's descriptor pool. */
static rlvk_result new_pool(rl_scenein *s)
{
    rlvk_descriptor_pool_size ps[3] = {
        { RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, RECORDS * 2 },
        { RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, RECORDS * 2 },
        { RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, RECORDS },
    };
    rlvk_descriptor_pool_create_info dp = {
        .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = RECORDS, .poolSizeCount = 3, .pPoolSizes = ps
    };
    return s->vk.vkCreateDescriptorPool(s->vk.device, &dp, NULL, &s->pool);
}

rl_scenein *rl_scenein_new(const rl_post_device *d)
{
    rl_scenein *s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    if (!rl_ffx_vk_load(&s->vk, d, "camera motion")) {
        free(s);
        return NULL;
    }
    if (!rl_ffx_pipeline_new(&s->vk, rl_post_spv_cammotion, sizeof rl_post_spv_cammotion, g_motion_binds, 5, 0, NULL,
                             0, 0, &s->motion_pipe))
        return failed(s, "the motion pipeline", 0);
    if (!rl_ffx_pipeline_new(&s->vk, rl_post_spv_decode, sizeof rl_post_spv_decode, g_decode_binds, 3, 0, NULL, 0, 0,
                             &s->decode_pipe))
        return failed(s, "the decode pipeline", 0);
    rlvk_result r;
    if ((r = new_pool(s)) != RLVK_SUCCESS)
        return failed(s, "vkCreateDescriptorPool", r);
    rlvk_buffer_create_info bi = { .sType = RLVK_ST_BUFFER_CREATE_INFO,
                                   .size = CB_STRIDE * RECORDS,
                                   .usage = RLVK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | RLVK_BUFFER_USAGE_TRANSFER_DST_BIT };
    if ((r = s->vk.vkCreateBuffer(s->vk.device, &bi, NULL, &s->cb)) != RLVK_SUCCESS)
        return failed(s, "vkCreateBuffer", r);
    rlvk_memory_requirements req;
    s->vk.vkGetBufferMemoryRequirements(s->vk.device, s->cb, &req);
    if (!rl_ffx_bind_memory(&s->vk, &req, &s->cb_memory) ||
        s->vk.vkBindBufferMemory(s->vk.device, s->cb, s->cb_memory, 0) != RLVK_SUCCESS)
        return failed(s, "the constant buffer's memory", 0);
    return s;
}

/** @brief Makes *im at least w x h of format (sizes in size), unless records still use the old one. */
static bool fit(rl_scenein *s, rl_ffx_image *im, uint32_t size[2], int32_t format, uint32_t w, uint32_t h, bool *fresh,
                bool target)
{
    if (size[0] >= w && size[1] >= h && im->image)
        return true;
    /* Only replacing an image can invalidate a pending command. A late first use (e.g. UI diff) is safe. */
    if (im->image && s->pending)
        return false;
    rl_ffx_image_free(&s->vk, im);
    size[0] = size[1] = 0;
    /* the motion image is also a colour target: a motion hook draws objects' own motion over the camera's */
    if (!rl_ffx_image_new_usage(&s->vk, format, w, h, 1, target ? RLVK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0, im)) {
        rl_ffx_image_free(&s->vk, im);
        return false;
    }
    size[0] = w;
    size[1] = h;
    *fresh = true;
    return true;
}

/** @brief A descriptor set of pipe p with a sampled view, a storage view and the constants at off. */
static rlvk_handle set_of(rl_scenein *s, const rl_ffx_pipeline *p, rlvk_handle sampled, rlvk_handle storage,
                          uint32_t off, uint32_t range, rlvk_handle storage2, rlvk_handle geometry)
{
    rlvk_handle set = 0;
    rlvk_descriptor_set_allocate_info da = { .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
                                             .descriptorPool = s->pool,
                                             .descriptorSetCount = 1,
                                             .pSetLayouts = &p->set_layout };
    if (s->vk.vkAllocateDescriptorSets(s->vk.device, &da, &set) != RLVK_SUCCESS)
        return 0;
    rlvk_descriptor_image_info ii[4] = {
        { .imageView = sampled, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
        { .imageView = storage, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
        { .imageView = storage2, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
        { .imageView = geometry ? geometry : sampled, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
    };
    rlvk_descriptor_buffer_info bi = { .buffer = s->cb, .offset = off, .range = range };
    rlvk_write_descriptor_set wr[5];
    for (uint32_t i = 0; i < 2; i++)
        wr[i] = (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                                             .dstSet = set,
                                             .dstBinding = i,
                                             .descriptorCount = 1,
                                             .descriptorType = i ? RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                                                 : RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                             .pImageInfo = &ii[i] };
    wr[2] = (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                                         .dstSet = set,
                                         .dstBinding = 2,
                                         .descriptorCount = 1,
                                         .descriptorType = RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                         .pBufferInfo = &bi };
    wr[3] = (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                                         .dstSet = set,
                                         .dstBinding = 3,
                                         .descriptorCount = 1,
                                         .descriptorType = p == &s->diff_pipe ? RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE
                                                                              : RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                         .pImageInfo = &ii[2] };
    wr[4] = wr[0];
    wr[4].dstBinding = 4;
    wr[4].pImageInfo = &ii[3];
    if (sampled)
        s->vk.vkUpdateDescriptorSets(s->vk.device, p == &s->motion_pipe ? 5 : storage2 ? 4 : 3, wr, 0, NULL);
    else
        s->vk.vkUpdateDescriptorSets(s->vk.device, 1, wr + 1, 0, NULL);
    return set;
}

/** @brief Moves a newly made image to the general layout (cleared) in cmd. */
static void first_use(rl_scenein *s, uint64_t cmd, rlvk_handle image)
{
    const uint32_t cs = RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, xfer = RLVK_PIPELINE_STAGE_TRANSFER_BIT;
    rlvk_image_memory_barrier ib = { .sType = RLVK_ST_IMAGE_MEMORY_BARRIER,
                                     .dstAccessMask = RLVK_ACCESS_TRANSFER_WRITE_BIT | RLVK_ACCESS_SHADER_READ_BIT |
                                                      RLVK_ACCESS_SHADER_WRITE_BIT,
                                     .oldLayout = RLVK_IMAGE_LAYOUT_UNDEFINED,
                                     .newLayout = RLVK_IMAGE_LAYOUT_GENERAL,
                                     .srcQueueFamilyIndex = (uint32_t)RLVK_QUEUE_FAMILY_IGNORED,
                                     .dstQueueFamilyIndex = (uint32_t)RLVK_QUEUE_FAMILY_IGNORED,
                                     .image = image,
                                     .subresourceRange = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    s->vk.vkCmdPipelineBarrier(cmd, cs | xfer, cs | xfer, 0, 0, NULL, 0, NULL, 1, &ib);
    rl_ffx_clear(&s->vk, cmd, image, 0.0f, 0.0f);
    rl_ffx_barrier(&s->vk, cmd, xfer, RLVK_ACCESS_TRANSFER_WRITE_BIT, cs,
                   RLVK_ACCESS_SHADER_READ_BIT | RLVK_ACCESS_SHADER_WRITE_BIT);
}

/** @brief Camera motion passes recorded by every rl_scenein (rl_motion_passes). */
static uint32_t g_passes;

uint32_t rl_motion_passes(void) { return __atomic_load_n(&g_passes, __ATOMIC_RELAXED); }

static bool convert(rl_scenein *s, uint64_t cmd, rlvk_handle src, rlvk_handle dst, rl_upscale_rect rect, uint32_t transfer,
                    float detail, uint32_t tile);

bool rl_scenein_before(rl_scenein *s, uint64_t cmd, const rl_upscale_inputs *in, rl_upscale_inputs *stage, bool expand)
{
    *stage = *in;
    bool motion = in->camera_motion && in->depth.handle && !in->motion.handle;
    if (!s || !cmd || (!motion && !expand && !rl_scenein_decodes(in)))
        return s != NULL && cmd != 0;
    uint32_t rw = in->in.width, rh = in->in.height, ow = in->out_rect.width, oh = in->out_rect.height;
    if (!s->pool || !rw || !rh || !ow || !oh || s->used + motion + expand + rl_scenein_decodes(in) > RECORDS)
        return false;
    if (expand && !fit(s, &s->color, s->color_size, RLVK_FORMAT_R16G16B16A16_SFLOAT,
                       in->color.width, in->color.height, &s->color_fresh, false))
        return false;
    if (motion && !fit(s, &s->motion, s->motion_size, RLVK_FORMAT_R16G16_SFLOAT, rw, rh, &s->motion_fresh, true))
        return false;
    /* A depth rectangle of another size: the pass also writes the depth at the render size (else a 1x1 stand-in). */
    const rl_upscale_rect *dr = &in->depth_rect;
    bool resample = motion && dr->width && dr->height && (dr->width != rw || dr->height != rh);
    if (motion && !fit(s, &s->depth, s->depth_size, RLVK_FORMAT_R32_SFLOAT, resample ? rw : 1, resample ? rh : 1,
                       &s->depth_fresh, false))
        return false;
    if (rl_scenein_decodes(in) &&
        !fit(s, &s->picture, s->picture_size, RLVK_FORMAT_R16G16B16A16_SFLOAT, ow, oh, &s->picture_fresh, false))
        return false;
    const uint32_t cs = RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, xfer = RLVK_PIPELINE_STAGE_TRANSFER_BIT;
    const uint32_t rw_access = RLVK_ACCESS_SHADER_READ_BIT | RLVK_ACCESS_SHADER_WRITE_BIT;
    if (s->motion_fresh && motion) {
        first_use(s, cmd, s->motion.image);
        s->motion_fresh = false;
    }
    if (s->depth_fresh && motion) {
        first_use(s, cmd, s->depth.image);
        s->depth_fresh = false;
    }
    if (s->picture_fresh && rl_scenein_decodes(in)) {
        first_use(s, cmd, s->picture.image);
        s->picture_fresh = false;
    }
    if (expand) {
        if (s->color_fresh) {
            first_use(s, cmd, s->color.image);
            s->color_fresh = false;
        }
        /* RGB9E5 unpacks in the view. A UNORM alias of the sRGB resolve needs a transfer as well. */
        bool srgb = in->color_transfer == RL_UPSCALE_TRANSFER_SRGB;
        if (srgb)
            stage->color_transfer = RL_UPSCALE_TRANSFER_LINEAR;
        rl_upscale_rect rect = { 0, 0, in->color.width, in->color.height };
        if (!convert(s, cmd, in->color.handle, s->color.view, rect,
                     srgb ? RL_UPSCALE_TRANSFER_SRGB : RL_UPSCALE_TRANSFER_LINEAR, 0, 0))
            return false;
        rl_ffx_barrier(&s->vk, cmd, cs, rw_access, cs, rw_access);
        stage->color = (rl_upscale_image){ .handle = s->color.view, .image = s->color.image,
                                           .width = s->color_size[0], .height = s->color_size[1],
                                           .format = RLVK_FORMAT_R16G16B16A16_SFLOAT };
    }
    if (motion) {
        uint32_t off = s->used * CB_STRIDE;
        rlvk_handle set =
            set_of(s, &s->motion_pipe, in->depth.handle, s->motion.view, off, sizeof(cb_motion), s->depth.view,
                   in->geometry_motion.handle);
        if (!set)
            return false;
        s->used++;
        s->pending = true;
        cb_motion c = {
            .origin = { (int32_t)(dr->width ? dr->x : in->in.x), (int32_t)(dr->width ? dr->y : in->in.y) },
            .size = { (int32_t)rw, (int32_t)rh },
            .jitter = { in->jitter[0], in->jitter[1] },
            .flags = (in->reset ? 0 : F_PREVIOUS) | (in->clip_y_up ? F_Y_UP : 0) |
                     (in->depth_minus_one ? F_DEPTH_MINUS_ONE : 0) | (resample ? F_RESAMPLE : 0) |
                     (in->geometry_motion.handle ? F_GEOMETRY : 0),
            .dsize = { (int32_t)(resample ? dr->width : rw), (int32_t)(resample ? dr->height : rh) },
        };
        memcpy(c.reproject, in->reproject, sizeof c.reproject);
        s->vk.vkCmdUpdateBuffer(cmd, s->cb, off, sizeof c, &c);
        rl_ffx_barrier(&s->vk, cmd, cs | xfer, rw_access | RLVK_ACCESS_TRANSFER_WRITE_BIT, cs,
                       rw_access | RLVK_ACCESS_UNIFORM_READ_BIT);
        s->vk.vkCmdBindPipeline(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, s->motion_pipe.pipe);
        s->vk.vkCmdBindDescriptorSets(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, s->motion_pipe.layout, 0, 1, &set, 0,
                                      NULL);
        s->vk.vkCmdDispatch(cmd, (rw + 7) / 8, (rh + 7) / 8, 1);
        __atomic_add_fetch(&g_passes, 1, __ATOMIC_RELAXED);
        rl_ffx_barrier(&s->vk, cmd, cs, rw_access, cs, rw_access);
        if (g_hook)
            g_hook(g_hook_user, cmd, (uint64_t)s->motion.image, (uint64_t)s->motion.view, rw, rh, in);
        stage->motion = (rl_upscale_image){ .handle = s->motion.view,
                                            .width = s->motion_size[0],
                                            .height = s->motion_size[1],
                                            .image = s->motion.image,
                                            .format = RLVK_FORMAT_R16G16_SFLOAT };
        stage->motion_display_size = false;
        stage->motion_jittered = false;
        stage->motion_scale[0] = stage->motion_scale[1] = 1.0f;
        if (resample) {
            /* The upscaler reads depth at in's origin: the resampled image starts at 0,0 (motion likewise). */
            stage->depth = (rl_upscale_image){ .handle = s->depth.view,
                                               .width = s->depth_size[0],
                                               .height = s->depth_size[1],
                                               .image = s->depth.image,
                                               .format = RLVK_FORMAT_R32_SFLOAT };
            stage->depth_rect = (rl_upscale_rect){ 0 };
        }
    }
    if (rl_scenein_decodes(in)) {
        stage->out = (rl_upscale_image){ .handle = s->picture.view,
                                         .width = s->picture_size[0],
                                         .height = s->picture_size[1],
                                         .image = s->picture.image,
                                         .format = RLVK_FORMAT_R16G16B16A16_SFLOAT };
        stage->out_rect = (rl_upscale_rect){ 0, 0, ow, oh };
    }
    return true;
}

bool rl_scenein_after(rl_scenein *s, uint64_t cmd, const rl_upscale_inputs *in)
{
    if (!rl_scenein_decodes(in))
        return true;
    if (!s || !cmd || !s->pool || s->used == RECORDS || !s->picture.image)
        return false;
    /* decode.comp: the sRGB return pass encodes rather than decodes. */
    enum { TO_SRGB = 3 };
    uint32_t transfer = in->color_transfer == RL_UPSCALE_TRANSFER_SRGB ? TO_SRGB : in->color_transfer;
    return convert(s, cmd, s->picture.view, in->out.handle, in->out_rect, transfer, in->scene_detail,
                   in->scene_tile);
}

static bool convert(rl_scenein *s, uint64_t cmd, rlvk_handle src, rlvk_handle dst, rl_upscale_rect rect, uint32_t transfer,
                    float detail, uint32_t tile)
{
    uint32_t off = s->used * CB_STRIDE;
    rlvk_handle set = set_of(s, &s->decode_pipe, src, dst, off, sizeof(cb_decode), 0, 0);
    if (!set)
        return false;
    s->used++;
    s->pending = true;
    cb_decode c = { .origin = { (int32_t)rect.x, (int32_t)rect.y },
                    .size = { (int32_t)rect.width, (int32_t)rect.height }, .transfer = transfer,
                    .detail = detail, .tile = tile };
    const uint32_t cs = RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, xfer = RLVK_PIPELINE_STAGE_TRANSFER_BIT;
    const uint32_t rw_access = RLVK_ACCESS_SHADER_READ_BIT | RLVK_ACCESS_SHADER_WRITE_BIT;
    s->vk.vkCmdUpdateBuffer(cmd, s->cb, off, sizeof c, &c);
    rl_ffx_barrier(&s->vk, cmd, cs | xfer, rw_access | RLVK_ACCESS_TRANSFER_WRITE_BIT, cs,
                   rw_access | RLVK_ACCESS_UNIFORM_READ_BIT);
    s->vk.vkCmdBindPipeline(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, s->decode_pipe.pipe);
    s->vk.vkCmdBindDescriptorSets(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, s->decode_pipe.layout, 0, 1, &set, 0, NULL);
    s->vk.vkCmdDispatch(cmd, (rect.width + 7) / 8, (rect.height + 7) / 8, 1);
    return true;
}

bool rl_scenein_save_ui(rl_scenein *s, uint64_t cmd, const rl_upscale_image *guest, rl_upscale_rect crop)
{
    bool fresh = false;
    if (!fit(s, &s->before_ui, s->ui_size, RLVK_FORMAT_R8G8B8A8_UNORM, crop.width, crop.height, &fresh, false))
        return false;
    const uint32_t xfer = RLVK_PIPELINE_STAGE_TRANSFER_BIT;
    if (fresh) {
        first_use(s, cmd, s->before_ui.image);
        rl_ffx_barrier(&s->vk, cmd, xfer, RLVK_ACCESS_TRANSFER_WRITE_BIT, xfer, RLVK_ACCESS_TRANSFER_WRITE_BIT);
    }
    rlvk_image_copy c = { .srcSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, guest->level, guest->layer, 1 },
                          .srcOffset = { (int32_t)crop.x, (int32_t)crop.y, 0 },
                          .dstSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                          .extent = { crop.width, crop.height, 1 } };
    s->vk.vkCmdCopyImage(cmd, guest->image, RLVK_IMAGE_LAYOUT_GENERAL, s->before_ui.image, RLVK_IMAGE_LAYOUT_GENERAL,
                         1, &c);
    s->crop = crop;
    s->saved_guest = guest->handle;
    s->pending = true;
    return true;
}

bool rl_scenein_finish(rl_scenein *s, uint64_t cmd, const rl_upscale_image *native, const rl_upscale_image *guest)
{
    if (!s->pool || s->used == RECORDS || (guest && (!s->saved_guest || guest->handle != s->saved_guest)))
        return false;
    static const rl_ffx_bind binds[] = {
        { 0, 1, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
        { 0, 0, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
        { 0, 2, RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER },
        { 0, 3, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    };
    rl_ffx_pipeline *p = guest ? &s->diff_pipe : &s->finish_pipe;
    const uint32_t *spv = guest ? rl_post_spv_finish_diff : rl_post_spv_finish;
    uint32_t bytes = guest ? sizeof rl_post_spv_finish_diff : sizeof rl_post_spv_finish;
    if (!p->pipe && !rl_ffx_pipeline_new(&s->vk, spv, bytes, binds, guest ? 4 : 1, 0, NULL, 0, 0, p))
        return false;
    uint32_t off = s->used * CB_STRIDE;
    rlvk_handle set = set_of(s, p, guest ? s->before_ui.view : 0, native->handle, off, sizeof s->crop,
                             guest ? guest->handle : 0, 0);
    if (!set)
        return false;
    if (guest) {
        s->vk.vkCmdUpdateBuffer(cmd, s->cb, off, sizeof s->crop, &s->crop);
        rl_ffx_barrier(&s->vk, cmd, RLVK_PIPELINE_STAGE_TRANSFER_BIT, RLVK_ACCESS_TRANSFER_WRITE_BIT,
                       RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RLVK_ACCESS_SHADER_READ_BIT | RLVK_ACCESS_UNIFORM_READ_BIT);
    }
    s->saved_guest = 0;
    s->used++;
    s->pending = true;
    s->vk.vkCmdBindPipeline(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, p->pipe);
    s->vk.vkCmdBindDescriptorSets(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, p->layout, 0, 1, &set, 0, NULL);
    s->vk.vkCmdDispatch(cmd, (native->width + 7) / 8, (native->height + 7) / 8, 1);
    return true;
}

void rl_scenein_slot(rl_scenein *s, uint32_t slot)
{
    if (!s)
        return;
    rl_slot_pools_select(&s->slots, slot, &s->pool, &s->used);
    if (!s->pool)
        new_pool(s);
}

void rl_scenein_retire_slot(rl_scenein *s, uint32_t slot)
{
    if (!s)
        return;
    bool idle;
    uint64_t pool = rl_slot_pools_reap(&s->slots, slot, &s->pool, &s->used, &idle);
    if (pool)
        s->vk.vkResetDescriptorPool(s->vk.device, pool, 0);
    if (idle)
        s->pending = false;
}

void rl_scenein_retire(rl_scenein *s)
{
    for (uint32_t slot = 0; slot < RL_SLOT_POOLS; slot++)
        rl_scenein_retire_slot(s, slot);
}

void rl_scenein_free(rl_scenein *s)
{
    if (!s)
        return;
    if (s->vk.vkDestroyImageView) {
        rl_ffx_image_free(&s->vk, &s->motion);
        rl_ffx_image_free(&s->vk, &s->depth);
        rl_ffx_image_free(&s->vk, &s->picture);
        rl_ffx_image_free(&s->vk, &s->color);
        rl_ffx_pipeline_free(&s->vk, &s->motion_pipe);
        rl_ffx_pipeline_free(&s->vk, &s->decode_pipe);
        rl_ffx_pipeline_free(&s->vk, &s->finish_pipe);
        rl_ffx_pipeline_free(&s->vk, &s->diff_pipe);
        rl_ffx_image_free(&s->vk, &s->before_ui);
        if (s->cb)
            s->vk.vkDestroyBuffer(s->vk.device, s->cb, NULL);
        if (s->cb_memory)
            s->vk.vkFreeMemory(s->vk.device, s->cb_memory, NULL);
        for (uint64_t pool; (pool = rl_slot_pools_drain(&s->slots, &s->pool)) != 0;)
            s->vk.vkDestroyDescriptorPool(s->vk.device, pool, NULL);
    }
    free(s);
}
