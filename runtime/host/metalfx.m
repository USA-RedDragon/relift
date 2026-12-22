/**
 * @file metalfx.m
 * @brief MetalFX on MoltenVK. A VkCommandBuffer is not an MTLCommandBuffer: it may not even have been translated
 * when the stage records. Two exported VkEvents bracket the native work, preserving all the caller's waits, bindings
 * and signals. The Metal command buffer must use a DIFFERENT queue on the same device, or its wait could block
 * the command buffer that signals it. No CPU readback, queue-idle or early submit of the caller's commands.
 */
#include "../core/metalfx.h"
#include "../core/core.h"
#include "../core/ffx.h"
#include "../core/post_data.h"
#include "../core/slotpool.h"

#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>


typedef struct metal_objects {
    int32_t type;
    const void *next;
} metal_objects;

typedef struct metal_queue {
    int32_t type;
    const void *next;
    rlvk_handle queue;
    id<MTLCommandQueue> metal;
} metal_queue;

typedef struct metal_texture {
    int32_t type;
    const void *next;
    rlvk_handle image, image_view, buffer_view;
    uint32_t plane;
    id<MTLTexture> metal;
} metal_texture;

typedef struct metal_event {
    int32_t type;
    const void *next;
    rlvk_handle semaphore, event;
    id<MTLSharedEvent> metal;
} metal_event;

typedef struct flight {
    metal_event ready, done;
    id<MTLCommandBuffer> commands;
    struct flight *next;
    uint32_t slot;
} flight;

typedef struct surface {
    rl_ffx_image im;
    id<MTLTexture> texture;
    int32_t format;
} surface;

struct rl_metalfx {
    rl_ffx_vk vk;
    void (*export_objects)(rlvk_handle, metal_objects *);
    rlvk_result (*create_event)(rlvk_handle, const void *, const void *, rlvk_handle *);
    void (*destroy_event)(rlvk_handle, rlvk_handle, const void *);
    void (*signal)(rlvk_handle, rlvk_handle, uint32_t);
    void (*wait)(rlvk_handle, uint32_t, const rlvk_handle *, uint32_t, uint32_t, uint32_t,
                 const rlvk_memory_barrier *, uint32_t, const void *, uint32_t, const void *);
    void (*upload)(rlvk_handle, rlvk_handle, rlvk_handle, int32_t, uint32_t, const rlvk_buffer_image_copy *);
    void (*copy)(rlvk_handle, rlvk_handle, int32_t, rlvk_handle, int32_t, uint32_t, const rlvk_image_copy *);
    id<MTLCommandQueue> queue;
    MTLSharedEventListener *listener;
    id<MTLFXSpatialScaler> spatial;
    id<MTLFXTemporalScaler> temporal;
    surface color, output, depth, motion;
    bool buffers, want_temporal, reset, hdr, auto_exposure;
    flight *pending;
    rl_ffx_pipeline inputs;
    rlvk_handle pool[RL_SLOT_POOLS], constants, memory;
    uint32_t used[RL_SLOT_POOLS], flights;
    float previous_jitter[2];
};

static void export_object(rl_metalfx *fx, void *request)
{
    metal_objects objects = { 1000311001, request };
    fx->export_objects(fx->vk.device, &objects);
}

bool rl_metalfx_available(bool temporal, char *why, size_t size)
{
    @autoreleasepool {
        if (@available(macOS 13.0, *)) {
            id<MTLDevice> device = MTLCreateSystemDefaultDevice();
            bool ok = device && (temporal ? [MTLFXTemporalScalerDescriptor supportsDevice:device]
                                          : [MTLFXSpatialScalerDescriptor supportsDevice:device]);
            [device release];
            if (ok)
                return true;
        }
        if (why && size)
            snprintf(why, size, "needs macOS 13 and a MetalFX-capable GPU");
        return false;
    }
}

static bool start(rl_metalfx *fx, const rl_post_device *d, bool temporal) API_AVAILABLE(macos(13.0))
{
    if (!d->queue || !rl_ffx_vk_load(&fx->vk, d, "MetalFX"))
        return false;
    void *(*get)(rlvk_handle, const char *);
    memcpy(&get, &d->get_device_proc_addr, sizeof get);
#define LOAD(member, name) do { void *p = get(d->device, #name); if (!p) return false; \
                               memcpy(&fx->member, &p, sizeof p); } while (0)
    LOAD(export_objects, vkExportMetalObjectsEXT);
    LOAD(create_event, vkCreateEvent);
    LOAD(destroy_event, vkDestroyEvent);
    LOAD(signal, vkCmdSetEvent);
    LOAD(wait, vkCmdWaitEvents);
    LOAD(upload, vkCmdCopyBufferToImage);
    LOAD(copy, vkCmdCopyImage);
#undef LOAD
    metal_queue q = { .type = 1000311003, .queue = d->queue };
    export_object(fx, &q);
    if (!q.metal || !(temporal ? [MTLFXTemporalScalerDescriptor supportsDevice:q.metal.device]
                               : [MTLFXSpatialScalerDescriptor supportsDevice:q.metal.device]))
        return false;
    fx->queue = [q.metal.device newCommandQueueWithMaxCommandBufferCount:128];
    if (!fx->queue)
        return false;
    fx->listener = [MTLSharedEventListener new];
    if (!fx->listener)
        [fx->queue release];
    return fx->listener != nil;
}

rl_metalfx *rl_metalfx_new(const rl_post_device *d, bool buffers, bool temporal)
{
    @autoreleasepool {
        if (@available(macOS 13.0, *)) {
            rl_metalfx *fx = calloc(1, sizeof *fx);
            if (fx && start(fx, d, temporal)) {
                fx->buffers = buffers;
                fx->want_temporal = temporal;
                return fx;
            }
            free(fx);
        }
        return NULL;
    }
}


static bool image(rl_metalfx *fx, surface *s, int32_t format, uint32_t w, uint32_t h)
{
    rl_metal_export export = { 1000311000, NULL, 8 };
    rlvk_image_create_info ci = {
        .sType = RLVK_ST_IMAGE_CREATE_INFO, .pNext = &export, .imageType = RLVK_IMAGE_TYPE_2D, .format = format,
        .extent = { w, h, 1 }, .mipLevels = 1, .arrayLayers = 1, .samples = RLVK_SAMPLE_COUNT_1_BIT,
        .usage = RLVK_IMAGE_USAGE_SAMPLED_BIT | RLVK_IMAGE_USAGE_STORAGE_BIT | RLVK_IMAGE_USAGE_TRANSFER_DST_BIT |
                 RLVK_IMAGE_USAGE_TRANSFER_SRC_BIT | RLVK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
    };
    rl_ffx_vk *vk = &fx->vk;
    if (vk->vkCreateImage(vk->device, &ci, NULL, &s->im.image) != RLVK_SUCCESS)
        return false;
    rlvk_memory_requirements req;
    vk->vkGetImageMemoryRequirements(vk->device, s->im.image, &req);
    if (!rl_ffx_bind_memory(vk, &req, &s->im.memory) ||
        vk->vkBindImageMemory(vk->device, s->im.image, s->im.memory, 0) != RLVK_SUCCESS)
        return false;
    metal_texture t = { .type = 1000311006, .image = s->im.image, .plane = 0x10  };
    export_object(fx, &t);
    s->format = format;
    s->texture = t.metal;
    if (s == &fx->depth || s == &fx->motion) {
        s->im.view = rl_ffx_view(vk, s->im.image, format, 0, 1);
        if (!s->im.view)
            return false;
    }
    return t.metal && t.metal.storageMode == MTLStorageModePrivate;
}

static void drop_images(rl_metalfx *fx)
{
    [fx->temporal release];
    fx->temporal = nil;
    rl_ffx_image_free(&fx->vk, &fx->depth.im);
    rl_ffx_image_free(&fx->vk, &fx->motion.im);
    fx->depth = fx->motion = (surface){ 0 };
    [fx->spatial release];
    fx->spatial = nil;
    rl_ffx_image_free(&fx->vk, &fx->color.im);
    rl_ffx_image_free(&fx->vk, &fx->output.im);
    fx->color = fx->output = (surface){ 0 };
}

static bool color_format(int32_t f)
{
    return f == RLVK_FORMAT_R8G8B8A8_UNORM || f == RLVK_FORMAT_B8G8R8A8_UNORM || f == RLVK_FORMAT_R16G16B16A16_SFLOAT;
}


enum { INPUT_SETS = 64, STRIDE = 256 };
static const rl_ffx_bind bindings[] = {
    { 0, 0, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE }, { 0, 1, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    { 0, 2, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE }, { 0, 3, RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER },
    { 0, 4, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
};

static bool make_inputs(rl_metalfx *fx, uint32_t slot)
{
    rl_ffx_vk *vk = &fx->vk;
    rlvk_descriptor_pool_size sizes[] = {
        { RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2 * INPUT_SETS },
        { RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 * INPUT_SETS },
        { RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, INPUT_SETS },
    };
    rlvk_descriptor_pool_create_info dp = { .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = INPUT_SETS, .poolSizeCount = 3, .pPoolSizes = sizes };
    if (!fx->pool[slot] && vk->vkCreateDescriptorPool(vk->device, &dp, NULL, &fx->pool[slot]) != RLVK_SUCCESS)
        return false;
    if (fx->inputs.pipe)
        return true;
    if (fx->constants)
        return false;
    rlvk_buffer_create_info bi = { .sType = RLVK_ST_BUFFER_CREATE_INFO, .size = STRIDE * INPUT_SETS * RL_SLOT_POOLS,
        .usage = RLVK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | RLVK_BUFFER_USAGE_TRANSFER_DST_BIT };
    if (vk->vkCreateBuffer(vk->device, &bi, NULL, &fx->constants) != RLVK_SUCCESS)
        return false;
    rlvk_memory_requirements req;
    vk->vkGetBufferMemoryRequirements(vk->device, fx->constants, &req);
    return rl_ffx_bind_memory(vk, &req, &fx->memory) &&
           vk->vkBindBufferMemory(vk->device, fx->constants, fx->memory, 0) == RLVK_SUCCESS &&
           rl_ffx_pipeline_new(vk, rl_post_spv_metalfx_inputs, sizeof rl_post_spv_metalfx_inputs, bindings, 5,
                               0, NULL, 0, 0, &fx->inputs);
}

static void convert(rl_metalfx *fx, uint64_t cmd, rlvk_handle set, const rl_upscale_inputs *in, uint32_t slot)
{
    rl_ffx_vk *vk = &fx->vk;
    const uint32_t w = in->in.width, h = in->in.height;

    struct {
        int32_t origin[2], size[2];
        float scale[2], unjitter[2];
        int32_t morigin[2], msize[2], flags, pad[3];
    } params = {
        .origin = { (int32_t)in->in.x, (int32_t)in->in.y }, .size = { (int32_t)w, (int32_t)h },
        .scale = { in->motion_scale[0], in->motion_scale[1] },
        .morigin = { (int32_t)in->out_rect.x, (int32_t)in->out_rect.y },
        .msize = { (int32_t)in->out_rect.width, (int32_t)in->out_rect.height },
        .flags = 2 | 4 | 8 | (in->motion_display_size ? 1 : 0),
    };
    for (int i = 0; i < 2; i++) {
        if (in->motion_jittered && !in->reset && !fx->reset)
            params.unjitter[i] = fx->previous_jitter[i] - in->jitter[i];
        fx->previous_jitter[i] = in->jitter[i];
    }
    fx->reset = false;
    uint32_t offset = STRIDE * (slot * INPUT_SETS + fx->used[slot]++);
    rlvk_descriptor_buffer_info bi = { .buffer = fx->constants, .offset = offset, .range = sizeof params };
    rlvk_handle views[] = { in->motion.handle, in->depth.handle, fx->motion.im.view, 0, fx->depth.im.view };
    rlvk_descriptor_image_info ii[5];
    rlvk_write_descriptor_set writes[5];
    for (uint32_t i = 0; i < 5; i++) {
        ii[i] = (rlvk_descriptor_image_info){ .imageView = views[i], .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL };
        writes[i] = (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = set,
            .dstBinding = i, .descriptorCount = 1, .descriptorType = bindings[i].type,
            .pImageInfo = i == 3 ? NULL : &ii[i], .pBufferInfo = i == 3 ? &bi : NULL };
    }
    vk->vkUpdateDescriptorSets(vk->device, 5, writes, 0, NULL);
    vk->vkCmdUpdateBuffer(cmd, fx->constants, offset, sizeof params, &params);
    const uint32_t cs = RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    rl_ffx_barrier(vk, cmd, cs | RLVK_PIPELINE_STAGE_TRANSFER_BIT,
                   RLVK_ACCESS_TRANSFER_WRITE_BIT | RLVK_ACCESS_SHADER_WRITE_BIT, cs,
                   RLVK_ACCESS_UNIFORM_READ_BIT | RLVK_ACCESS_SHADER_READ_BIT | RLVK_ACCESS_SHADER_WRITE_BIT);
    vk->vkCmdBindPipeline(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, fx->inputs.pipe);
    vk->vkCmdBindDescriptorSets(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, fx->inputs.layout, 0, 1, &set, 0, NULL);
    vk->vkCmdDispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
}

static bool prepare(rl_metalfx *fx, const rl_upscale_inputs *in) API_AVAILABLE(macos(13.0))
{
    int32_t color = fx->buffers ? RLVK_FORMAT_R8G8B8A8_UNORM : in->color.format;
    int32_t output = fx->buffers ? RLVK_FORMAT_R8G8B8A8_UNORM : in->out.format;
    uint32_t w = in->in.width, h = in->in.height, ow = in->out_rect.width, oh = in->out_rect.height;
    if (!color_format(color) || !color_format(output) || w > ow || h > oh ||
        (!fx->buffers && (!in->color.image || !in->out.image)))
        return false;
    rl_upscale_rect mv = in->motion_display_size ? in->out_rect : in->in;
    bool temporal = fx->want_temporal && in->depth.handle && in->motion.handle &&
                    in->depth.width >= in->in.x + w && in->depth.height >= in->in.y + h &&
                    in->motion.width >= mv.x + mv.width && in->motion.height >= mv.y + mv.height;
    if (fx->want_temporal && !temporal)
        return false;
    if ((temporal ? fx->temporal != nil : fx->spatial != nil) && color == fx->color.format &&
        output == fx->output.format && w == fx->color.texture.width && h == fx->color.texture.height &&
        ow == fx->output.texture.width && oh == fx->output.texture.height && fx->hdr == in->hdr &&
        fx->auto_exposure == in->auto_exposure)
        return true;
    if (fx->pending)
        return false;
    drop_images(fx);
    if (!image(fx, &fx->color, color, w, h) || !image(fx, &fx->output, output, ow, oh))
        return false;
    fx->hdr = in->hdr;
    fx->auto_exposure = in->auto_exposure;
    if (temporal) {
        if (!image(fx, &fx->depth, RLVK_FORMAT_R32_SFLOAT, w, h) ||
            !image(fx, &fx->motion, RLVK_FORMAT_R16G16_SFLOAT, w, h))
            return false;
        MTLFXTemporalScalerDescriptor *desc = [MTLFXTemporalScalerDescriptor new];
        desc.inputWidth = w;
        desc.inputHeight = h;
        desc.outputWidth = ow;
        desc.outputHeight = oh;
        desc.colorTextureFormat = fx->color.texture.pixelFormat;
        desc.outputTextureFormat = fx->output.texture.pixelFormat;
        desc.depthTextureFormat = fx->depth.texture.pixelFormat;
        desc.motionTextureFormat = fx->motion.texture.pixelFormat;
        desc.autoExposureEnabled = in->auto_exposure;
        fx->temporal = [desc newTemporalScalerWithDevice:fx->queue.device];
        [desc release];
        if (!fx->temporal)
            return false;
        fx->temporal.colorTexture = fx->color.texture;
        fx->temporal.outputTexture = fx->output.texture;
        fx->temporal.depthTexture = fx->depth.texture;
        fx->temporal.motionTexture = fx->motion.texture;
        fx->reset = true;
        rl_log(RL_LOG_INFO, "upscale", "MetalFX Temporal: %ux%u -> %ux%u on %s", w, h, ow, oh,
               fx->queue.device.name.UTF8String);
        return true;
    }
    MTLFXSpatialScalerDescriptor *desc = [MTLFXSpatialScalerDescriptor new];
    desc.inputWidth = w;
    desc.inputHeight = h;
    desc.outputWidth = ow;
    desc.outputHeight = oh;
    desc.colorTextureFormat = fx->color.texture.pixelFormat;
    desc.outputTextureFormat = fx->output.texture.pixelFormat;
    desc.colorProcessingMode = in->hdr ? MTLFXSpatialScalerColorProcessingModeHDR : MTLFXSpatialScalerColorProcessingModePerceptual;
    fx->spatial = [desc newSpatialScalerWithDevice:fx->queue.device];
    [desc release];
    if (!fx->spatial)
        return false;
    fx->spatial.colorTexture = fx->color.texture;
    fx->spatial.outputTexture = fx->output.texture;
    rl_log(RL_LOG_INFO, "upscale", "MetalFX Spatial: %ux%u -> %ux%u on %s", w, h, ow, oh,
           fx->queue.device.name.UTF8String);
    return true;
}

static bool make_event(rl_metalfx *fx, metal_event *e)
{
    rl_metal_export export = { 1000311000, NULL, 0x20 };
    const struct { int32_t type; const void *next; uint32_t flags; } ci = { 10, &export, 0 };
    e->type = 1000311010;
    if (fx->create_event(fx->vk.device, &ci, NULL, &e->event) != RLVK_SUCCESS)
        return false;
    export_object(fx, e);
    return e->metal && e->metal.signaledValue == 0;
}

static void drop_flight(rl_metalfx *fx, flight *f)
{
    [f->commands release];
    if (f->ready.event)
        fx->destroy_event(fx->vk.device, f->ready.event, NULL);
    if (f->done.event)
        fx->destroy_event(fx->vk.device, f->done.event, NULL);
    free(f);
}

static void transfer(rl_metalfx *fx, uint64_t cmd, surface *s, const rl_upscale_image *im,
                     rl_upscale_rect rect, bool output)
{
    const int32_t general = RLVK_IMAGE_LAYOUT_GENERAL;
    const rlvk_extent3d size = { rect.width, rect.height, 1 };
    const rlvk_image_subresource_layers base = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    if (fx->buffers) {
        rlvk_buffer_image_copy region = { .bufferOffset = ((uint64_t)rect.y * im->width + rect.x) * 4,
            .bufferRowLength = im->width, .imageSubresource = base, .imageExtent = size };
        if (output)
            fx->vk.vkCmdCopyImageToBuffer(cmd, s->im.image, general, im->handle, 1, &region);
        else
            fx->upload(cmd, im->handle, s->im.image, general, 1, &region);
    } else {
        rlvk_image_subresource_layers sub = { RLVK_IMAGE_ASPECT_COLOR_BIT, im->level, im->layer, 1 };
        rlvk_offset3d offset = { (int32_t)rect.x, (int32_t)rect.y, 0 }, zero = { 0 };
        rlvk_image_copy region = { .srcSubresource = output ? base : sub, .srcOffset = output ? zero : offset,
            .dstSubresource = output ? sub : base, .dstOffset = output ? offset : zero, .extent = size };
        fx->copy(cmd, output ? s->im.image : im->image, general, output ? im->image : s->im.image, general, 1, &region);
    }
}

static bool record(rl_metalfx *fx, uint64_t cmd, const rl_upscale_inputs *in, uint32_t slot) API_AVAILABLE(macos(13.0))
{
    if (fx->flights >= INPUT_SETS || !prepare(fx, in) || (fx->temporal && !make_inputs(fx, slot)))
        return false;
    flight *f = calloc(1, sizeof *f);
    if (!f)
        return false;
    f->commands = [[fx->queue commandBuffer] retain];
    if (!f->commands || !make_event(fx, &f->ready) || !make_event(fx, &f->done)) {
        drop_flight(fx, f);
        return false;
    }

    rlvk_handle set = 0;
    if (fx->temporal) {
        rlvk_descriptor_set_allocate_info da = { .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = fx->pool[slot], .descriptorSetCount = 1, .pSetLayouts = &fx->inputs.set_layout };
        if (fx->used[slot] >= INPUT_SETS || fx->vk.vkAllocateDescriptorSets(fx->vk.device, &da, &set) != RLVK_SUCCESS) {
            drop_flight(fx, f);
            return false;
        }
    }
    [f->commands encodeWaitForEvent:f->ready.metal value:1];
    if (fx->temporal) {
        id<MTLFXTemporalScaler> t = fx->temporal;
        t.reset = fx->reset || in->reset;
        t.depthReversed = in->depth_inverted;
        t.preExposure = in->pre_exposure > 0 ? in->pre_exposure : 1.0f;
        t.jitterOffsetX = in->jitter[0];
        t.jitterOffsetY = in->jitter[1];

        t.motionVectorScaleX = 1.0f;
        t.motionVectorScaleY = 1.0f;
        [t encodeToCommandBuffer:f->commands];
    } else {
        [fx->spatial encodeToCommandBuffer:f->commands];
    }
    [f->commands encodeSignalEvent:f->done.metal value:1];
    id<MTLSharedEvent> done = f->done.metal;
    [f->commands addCompletedHandler:^(id<MTLCommandBuffer> cb) {
        if (cb.status == MTLCommandBufferStatusError) {
            rl_log(RL_LOG_ERROR, "upscale", "MetalFX: %s", cb.error.localizedDescription.UTF8String);
            done.signaledValue = 1;
        }
    }];
    f->slot = slot;
    fx->flights++;
    f->next = fx->pending;
    fx->pending = f;

    id<MTLCommandBuffer> commands = f->commands;
    [f->ready.metal notifyListener:fx->listener atValue:1 block:^(id<MTLSharedEvent> event, uint64_t value) {
        (void)event;
        if (value == 1)
            [commands commit];
    }];
    const uint32_t xfer = RLVK_PIPELINE_STAGE_TRANSFER_BIT;
    rlvk_image_memory_barrier layouts[4];
    const surface *images[] = { &fx->color, &fx->output, &fx->depth, &fx->motion };
    uint32_t count = fx->temporal ? 4 : 2;
    for (uint32_t i = 0; i < count; i++)
        layouts[i] = (rlvk_image_memory_barrier){ .sType = RLVK_ST_IMAGE_MEMORY_BARRIER,
            .oldLayout = RLVK_IMAGE_LAYOUT_UNDEFINED, .newLayout = RLVK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = RLVK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = RLVK_QUEUE_FAMILY_IGNORED,
            .image = images[i]->im.image,
            .dstAccessMask = RLVK_ACCESS_TRANSFER_WRITE_BIT | RLVK_ACCESS_TRANSFER_READ_BIT | RLVK_ACCESS_SHADER_WRITE_BIT,
            .subresourceRange = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    const uint32_t stages = xfer | RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;

    rlvk_memory_barrier input = { .sType = RLVK_ST_MEMORY_BARRIER,
        .srcAccessMask = RLVK_ACCESS_TRANSFER_WRITE_BIT | RLVK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask = RLVK_ACCESS_TRANSFER_READ_BIT };
    fx->vk.vkCmdPipelineBarrier(cmd, stages, stages, 0, 1, &input, 0, NULL, count, layouts);
    transfer(fx, cmd, &fx->color, &in->color, in->in, false);
    if (fx->temporal)
        convert(fx, cmd, set, in, slot);
    fx->signal(cmd, f->ready.event, stages);
    rlvk_memory_barrier mb = { .sType = RLVK_ST_MEMORY_BARRIER, .dstAccessMask = RLVK_ACCESS_TRANSFER_READ_BIT };
    fx->wait(cmd, 1, &f->done.event, RLVK_PIPELINE_STAGE_HOST_BIT, xfer, 1, &mb, 0, NULL, 0, NULL);
    transfer(fx, cmd, &fx->output, &in->out, in->out_rect, true);
    return true;
}

bool rl_metalfx_scale(rl_metalfx *fx, uint64_t cmd, const rl_upscale_inputs *in, uint32_t slot)
{
    @autoreleasepool {
        if (@available(macOS 13.0, *)) {
            if (record(fx, cmd, in, slot))
                return true;
            fx->reset = true;
        }
        return false;
    }
}

void rl_metalfx_retire_slot(rl_metalfx *fx, uint32_t slot)
{
    if (!fx)
        return;
    if (fx->pool[slot])
        fx->vk.vkResetDescriptorPool(fx->vk.device, fx->pool[slot], 0);
    fx->used[slot] = 0;
    flight **at = &fx->pending;
    while (*at) {
        flight *f = *at;
        if (f->slot != slot) {
            at = &f->next;
            continue;
        }
        *at = f->next;
        fx->flights--;
        if (!f->ready.metal.signaledValue) {
            f->ready.metal.signaledValue = 2;
            fx->reset = true;
        }
        drop_flight(fx, f);
    }
}

void rl_metalfx_free(rl_metalfx *fx)
{
    if (!fx)
        return;
    for (uint32_t slot = 0; slot < RL_SLOT_POOLS; slot++) {
        rl_metalfx_retire_slot(fx, slot);
        if (fx->pool[slot])
            fx->vk.vkDestroyDescriptorPool(fx->vk.device, fx->pool[slot], NULL);
    }
    drop_images(fx);
    rl_ffx_pipeline_free(&fx->vk, &fx->inputs);
    if (fx->constants)
        fx->vk.vkDestroyBuffer(fx->vk.device, fx->constants, NULL);
    if (fx->memory)
        fx->vk.vkFreeMemory(fx->vk.device, fx->memory, NULL);
    [fx->listener release];
    [fx->queue release];
    free(fx);
}
