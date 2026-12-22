/**
 * @file afme_vk.c
 * @brief Android hardware-buffer import and foreign queue ownership for Snapdragon extrapolation.
 */
#if defined(__ANDROID__)
#include "afme_vk.h"
#include <relift/framegen.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>

static bool have_gl;
static pthread_once_t probe_once = PTHREAD_ONCE_INIT;

static void probe_gl(void)
{
    rl_afme_gl *g = rl_afme_gl_open();
    have_gl = g != NULL;
    rl_afme_gl_close(g);
}

bool rl_adreno_fg_available(char *why, size_t size)
{
    pthread_once(&probe_once, probe_gl);
    const char *error = NULL;
    const rlvk_dev *device = rl_vkdev_made() ? rl_vkdev() : NULL;
    if (!have_gl)
        error = "System GLES lacks GL_QCOM_frame_extrapolation";
    else if (device && !device->hardware_buffers)
        error = "Vulkan driver cannot share Android hardware buffers with GLES";
    if (why && size)
        snprintf(why, size, "%s", error ? error : "");
    return !error;
}

void rl_afme_image_free(const rlvk_dev *d, rl_afme_image *im)
{
    if (im->image)
        d->vkDestroyImage(d->device, im->image, NULL);
    if (im->memory)
        d->vkFreeMemory(d->device, im->memory, NULL);
    if (im->buffer)
        AHardwareBuffer_release(im->buffer);
    memset(im, 0, sizeof *im);
}

bool rl_afme_image_make(const rlvk_dev *d, rl_afme_image *im, uint32_t w, uint32_t h, int32_t format)
{
    if (im->buffer && im->width == w && im->height == h && im->format == format)
        return true;
    rl_afme_image_free(d, im);
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID get =
        (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)d->vkGetDeviceProcAddr(d->device, "vkGetAndroidHardwareBufferPropertiesANDROID");
    AHardwareBuffer_Desc desc = { .width = w, .height = h, .layers = 1, .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
        .usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT };
    if (!get || AHardwareBuffer_allocate(&desc, &im->buffer))
        return false;
    VkAndroidHardwareBufferPropertiesANDROID props = { .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID };
    if (get((VkDevice)(uintptr_t)d->device, im->buffer, &props) != VK_SUCCESS || !props.memoryTypeBits)
        goto fail;
    VkExternalMemoryImageCreateInfo external = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID };
    rlvk_image_create_info ci = { .sType = RLVK_ST_IMAGE_CREATE_INFO, .pNext = &external, .imageType = RLVK_IMAGE_TYPE_2D,
        .format = format, .extent = { w, h, 1 }, .mipLevels = 1, .arrayLayers = 1, .samples = RLVK_SAMPLE_COUNT_1_BIT,
        .tiling = RLVK_IMAGE_TILING_OPTIMAL,
        .usage = RLVK_IMAGE_USAGE_TRANSFER_SRC_BIT | RLVK_IMAGE_USAGE_TRANSFER_DST_BIT | RLVK_IMAGE_USAGE_SAMPLED_BIT | RLVK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .initialLayout = RLVK_IMAGE_LAYOUT_UNDEFINED };
    if (d->vkCreateImage(d->device, &ci, NULL, &im->image) != RLVK_SUCCESS)
        goto fail;

    VkMemoryDedicatedAllocateInfo dedicated = { .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
        .image = (VkImage)(uintptr_t)im->image };
    VkImportAndroidHardwareBufferInfoANDROID import = { .sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID,
        .pNext = &dedicated, .buffer = im->buffer };
    rlvk_memory_allocate_info alloc = { .sType = RLVK_ST_MEMORY_ALLOCATE_INFO, .pNext = &import,
        .allocationSize = props.allocationSize, .memoryTypeIndex = (uint32_t)__builtin_ctz(props.memoryTypeBits) };
    if (d->vkAllocateMemory(d->device, &alloc, NULL, &im->memory) != RLVK_SUCCESS ||
        d->vkBindImageMemory(d->device, im->image, im->memory, 0) != RLVK_SUCCESS)
        goto fail;
    im->width = w;
    im->height = h;
    im->format = format;
    return true;
fail:
    rl_afme_image_free(d, im);
    return false;
}

/** @brief The real frame was submitted first. Its fence protects the presenter's command buffer. System GLES
 * may be a different driver from Vulkan (Turnip), so use FOREIGN, not EXTERNAL. GL completes before reacquire.
 */
bool rl_afme_handoff(const rlvk_dev *d, rlvk_handle cmd, rlvk_handle fence, const rl_afme_image *prev,
                     const rl_afme_image *cur, const rl_afme_image *out, bool to_gl)
{
    rlvk_command_buffer_begin_info begin = { .sType = RLVK_ST_COMMAND_BUFFER_BEGIN_INFO,
        .flags = RLVK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (d->checked_WaitForFences(d->device, 1, &fence, 1, UINT64_MAX) != RLVK_SUCCESS ||
        d->vkResetCommandBuffer(cmd, 0) != RLVK_SUCCESS || d->vkBeginCommandBuffer(cmd, &begin) != RLVK_SUCCESS)
        return false;
    rlvk_image_memory_barrier barriers[3];
    const rlvk_handle images[] = { prev->image, cur->image, out->image };
    for (unsigned i = 0; i < 3; i++) {
        int32_t source = RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barriers[i] = (rlvk_image_memory_barrier){ .sType = RLVK_ST_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = to_gl && i < 2 ? RLVK_ACCESS_TRANSFER_READ_BIT | RLVK_ACCESS_TRANSFER_WRITE_BIT : 0,
            .dstAccessMask = to_gl ? 0 : RLVK_ACCESS_TRANSFER_READ_BIT | RLVK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = to_gl ? (i == 2 ? RLVK_IMAGE_LAYOUT_UNDEFINED : source) : RLVK_IMAGE_LAYOUT_GENERAL,
            .newLayout = to_gl ? RLVK_IMAGE_LAYOUT_GENERAL : source,
            .srcQueueFamilyIndex = to_gl ? d->family : VK_QUEUE_FAMILY_FOREIGN_EXT,
            .dstQueueFamilyIndex = to_gl ? VK_QUEUE_FAMILY_FOREIGN_EXT : d->family, .image = images[i],
            .subresourceRange = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    }
    d->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                            0, NULL, 0, NULL, 3, barriers);
    if (d->vkEndCommandBuffer(cmd) != RLVK_SUCCESS)
        return false;

    rlvk_fence_create_info create = { .sType = RLVK_ST_FENCE_CREATE_INFO };
    rlvk_handle done;
    if (d->vkCreateFence(d->device, &create, NULL, &done) != RLVK_SUCCESS)
        return false;
    rlvk_submit_info submit = { .sType = RLVK_ST_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    rl_vkdev_queue_lock();
    rlvk_result result = d->checked_QueueSubmit(d->queue, 1, &submit, done);
    rl_vkdev_queue_unlock();
    if (result == RLVK_SUCCESS)
        result = d->checked_WaitForFences(d->device, 1, &done, 1, UINT64_MAX);
    d->vkDestroyFence(d->device, done, NULL);
    return result == RLVK_SUCCESS;
}
#endif
