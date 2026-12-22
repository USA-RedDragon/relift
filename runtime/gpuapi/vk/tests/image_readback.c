#include "../vk_format.c"
#include "../vk_image.c"
#include "../vk_props.c"
#include "call_fixture.h"
#include <assert.h>

struct vkf_map { void *items[16]; };
static vkf_map decoded, uploads;
static unsigned reads, copies, creates, queries;
static VkFormat native;
static VkImageCreateInfo create_info;
static VkCopyImageToBufferInfo2 read_info;
static VkFormat expected;
static const vkf_decode_format bc = { VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_R8G8B8A8_UNORM, 4, 4, 8, 4, 0 };
static VkPhysicalDeviceImageFormatInfo2 query_info;
static VkImageFormatProperties2 query_out;

#define READ_FEATURES (VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT)
#define IMAGE_FEATURES (READ_FEATURES | VK_FORMAT_FEATURE_TRANSFER_DST_BIT)
static const vkf_switch_format formats[] = {
    { VK_FORMAT_X8_D24_UNORM_PACK32, { IMAGE_FEATURES, IMAGE_FEATURES, 0 } },
    { VK_FORMAT_D24_UNORM_S8_UINT, { IMAGE_FEATURES, IMAGE_FEATURES, 0 } },
    { VK_FORMAT_BC1_RGBA_UNORM_BLOCK, { IMAGE_FEATURES, IMAGE_FEATURES, 0 } },
};
const vkf_switch_profile vkf_switch = { .formats = formats, .format_count = sizeof formats / sizeof formats[0] };

vkf_map *vkf_map_new(void) { static vkf_map depth; return &depth; }
void *vkf_map_get(const vkf_map *m, uint64_t key) { assert(m && key < 16); return m->items[key]; }
void vkf_map_put(vkf_map *m, uint64_t key, void *p) { assert(m && key < 16); m->items[key] = p; }
void *vkf_alloc(vkf_call *k, size_t n)
{
    static max_align_t scratch[64];
    (void)k; assert(n <= sizeof scratch); return scratch;
}
void vkf_split_out(vkf_call *k) { (void)k; }

VkImageCreateInfo *vkg_ain_VkImageCreateInfo(vkf_call *k, uint64_t g, uint64_t n)
{
    (void)k; assert(g && n == 1); return &create_info;
}
VkCopyImageToBufferInfo2 *vkg_ain_VkCopyImageToBufferInfo2(vkf_call *k, uint64_t g, uint64_t n)
{
    (void)k; assert(g && n == 1); return &read_info;
}
const vkf_decode_format *vkf_decode_format_of(VkFormat f) { return f == bc.format ? &bc : NULL; }
const vkf_decode_format *vkf_decode_for(const vkf_dev *d, VkFormat f) { (void)d; return vkf_decode_format_of(f); }
VkFormat vkf_decode_host_format(const vkf_fns *fns, VkPhysicalDevice pd, VkFormat f)
{
    (void)fns; (void)pd; return f == bc.format ? bc.host : f;
}
VkPhysicalDeviceImageFormatInfo2 *vkg_ain_VkPhysicalDeviceImageFormatInfo2(vkf_call *k, uint64_t g, uint64_t n)
{
    (void)k; assert(g && n == 1); return &query_info;
}
VkImageFormatProperties2 *vkg_ain_VkImageFormatProperties2(vkf_call *k, uint64_t g, uint64_t n)
{
    (void)k; assert(g && n == 1); return &query_out;
}
void vkg_aout_VkImageFormatProperties2(vkf_call *k, uint64_t g, const VkImageFormatProperties2 *p, uint64_t n)
{
    (void)k; assert(g && p == &query_out && n == 1);
}
VkResult vkf_mem_upload_bytes(vkf_call *k, VkDevice d, uint64_t m, uint64_t off, uint64_t size,
                              const uint8_t **out, bool *unmap, bool *cached)
{
    (void)k; (void)d; (void)m; (void)off; (void)size; (void)out; (void)unmap; (void)cached; abort();
}
void vkf_mem_bytes_done(vkf_call *k, VkDevice d, uint64_t m, bool unmap) { (void)k; (void)d; (void)m; (void)unmap; abort(); }
void vkf_decode_region(const vkf_decode_format *f, const uint8_t *src, uint64_t row, uint64_t pitch, uint32_t w,
                       uint32_t h, uint32_t slices, uint8_t *dst)
{
    (void)f; (void)src; (void)row; (void)pitch; (void)w; (void)h; (void)slices; (void)dst; abort();
}
void vkf_decode_note(uint64_t src, uint64_t out, uint64_t ns) { (void)src; (void)out; (void)ns; abort(); }

static void VKAPI_PTR properties(VkPhysicalDevice d, VkFormat f, VkFormatProperties *p)
{
    (void)d;
    if ((f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_X8_D24_UNORM_PACK32) && f != native)
        return;
    p->linearTilingFeatures = IMAGE_FEATURES;
    p->optimalTilingFeatures = IMAGE_FEATURES | VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
}
static VkResult VKAPI_PTR image_properties(VkPhysicalDevice d, VkFormat f, VkImageType type, VkImageTiling tiling,
                                           VkImageUsageFlags usage, VkImageCreateFlags flags, VkImageFormatProperties *out)
{
    (void)type; (void)tiling; (void)usage; (void)flags;
    assert(d && f == expected && out);
    queries++;
    return VK_SUCCESS;
}
static VkResult VKAPI_PTR image_properties2(VkPhysicalDevice d, const VkPhysicalDeviceImageFormatInfo2 *info,
                                            VkImageFormatProperties2 *out)
{
    return image_properties(d, info->format, info->type, info->tiling, info->usage, info->flags, &out->imageFormatProperties);
}
static VkResult VKAPI_PTR extensions(VkPhysicalDevice d, const char *layer, uint32_t *n, VkExtensionProperties *p)
{
    (void)d; (void)layer; (void)p; *n = 0; return VK_SUCCESS;
}
static VkResult VKAPI_PTR create_image(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *out)
{
    static uintptr_t serial;
    assert(d && !a && ci->format == expected);
    creates++;
    *out = (VkImage)++serial;
    return VK_SUCCESS;
}
static void VKAPI_PTR read_image(VkCommandBuffer cb, VkImage img, VkImageLayout layout, VkBuffer buf, uint32_t n,
                                 const VkBufferImageCopy *rg)
{
    (void)layout; (void)buf; assert(cb && img && n && rg); reads++;
}
static void VKAPI_PTR read_image2(VkCommandBuffer cb, const VkCopyImageToBufferInfo2 *info)
{
    assert(cb && info && info->srcImage); reads++;
}
static void VKAPI_PTR copy_image(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl,
                                 uint32_t n, const VkImageCopy *rg)
{
    (void)sl; (void)dl;
    assert(cb && src == (VkImage)3 && dst == (VkImage)4 && n == 1 && rg->extent.width == 4);
    copies++;
}
static int32_t make_image(VkFormat guest, VkFormat host, VkImageUsageFlags usage)
{
    expected = host;
    create_info = (VkImageCreateInfo){ .format = guest, .imageType = VK_IMAGE_TYPE_2D,
                                       .extent = { 4, 4, 1 }, .mipLevels = 1, .arrayLayers = 1, .usage = usage };
    VkImageCreateInfo memory[2] = { [1] = create_info };
    rl_ctx c = { .x = { 1, sizeof(memory[0]) } };
    return (int32_t)vkh_vkCreateImage(&c, (uint8_t *)memory);
}
static void check_read(uint64_t img, VkImageAspectFlags aspect, VkResult wanted)
{
    for (unsigned api = 0; api < 2; api++) {
        VkBufferImageCopy rg[2] = { [1].imageSubresource.aspectMask = aspect };
        VkBufferImageCopy2 rg2 = { .imageSubresource = rg[1].imageSubresource };
        read_info = (VkCopyImageToBufferInfo2){ .srcImage = (VkImage)(uintptr_t)img, .regionCount = 1, .pRegions = &rg2 };
        rl_ctx c = { .x = { 5, img, 0, 7, 1, sizeof rg[0] } };
        reads = 0;
        if (api)
            vkh_vkCmdCopyImageToBuffer2(&c, NULL);
        else
            vkh_vkCmdCopyImageToBuffer(&c, (uint8_t *)rg);
        assert(reads == (wanted == VK_SUCCESS));
        VkCommandBuffer cb = (VkCommandBuffer)5;
        vkf_call k = { .obj = &obj, .fns = &table };
        assert(vkf_decode_uploads(&k, NULL, &cb, 1, false, "test") == wanted);
        vkf_decode_cb_reset(&table, NULL, &device, cb, true);
        assert(vkf_decode_uploads(&k, NULL, &cb, 1, false, "test") == VK_SUCCESS);
    }
}
static void check_queries(VkFormat guest, VkFormat host)
{
    expected = host;
    const VkImageUsageFlags src = VK_IMAGE_USAGE_TRANSFER_SRC_BIT, dst = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkFormatProperties props = guest_format(&(vkf_call){ .fns = &table }, (VkPhysicalDevice)1, guest);
    assert((props.optimalTilingFeatures & READ_FEATURES) == (guest == host ? READ_FEATURES : 0));
    assert(props.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_DST_BIT);
    assert((props.linearTilingFeatures & READ_FEATURES) == (guest == host || guest == bc.format ? READ_FEATURES : 0));
    for (unsigned i = 0; i < 2; i++) {
        const VkImageUsageFlags usage = i ? dst : src;
        const VkResult result = guest != host && !i ? VK_ERROR_FORMAT_NOT_SUPPORTED : VK_SUCCESS;
        rl_ctx c = { .x = { 1, guest, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage } };
        queries = 0;
        assert((int32_t)vkh_vkGetPhysicalDeviceImageFormatProperties(&c, NULL) == result);
        assert(queries == (result == VK_SUCCESS));
        query_info = (VkPhysicalDeviceImageFormatInfo2){ .format = guest, .type = VK_IMAGE_TYPE_2D,
                                                         .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage };
        c = (rl_ctx){ .x = { 1, 1, 2 } };
        assert((int32_t)vkh_vkGetPhysicalDeviceImageFormatProperties2(&c, NULL) == result);
        assert(queries == 2u * (result == VK_SUCCESS));
        assert(query_info.format == guest);
    }
}

int main(int argc, char **argv)
{
    table.f[VKG_vkGetPhysicalDeviceFormatProperties] = (void (*)(void))properties;
    table.f[VKG_vkGetPhysicalDeviceImageFormatProperties] = (void (*)(void))image_properties;
    table.f[VKG_vkGetPhysicalDeviceImageFormatProperties2] = (void (*)(void))image_properties2;
    table.f[VKG_vkEnumerateDeviceExtensionProperties] = (void (*)(void))extensions;
    table.f[VKG_vkCreateImage] = (void (*)(void))create_image;
    table.f[VKG_vkCmdCopyImageToBuffer] = (void (*)(void))read_image;
    table.f[VKG_vkCmdCopyImageToBuffer2] = (void (*)(void))read_image2;
    table.f[VKG_vkCmdCopyImage] = (void (*)(void))copy_image;
    device.images = &decoded;
    device.uploads = &uploads;
    device.decoding = true;
    device.host_limits.maxImageDimension2D = 4096;
    device.host_limits.maxImageArrayLayers = 256;
    pthread_mutex_init(&device.decode_lock, NULL);
    vkf_call k = { .fns = &table, .obj = &obj };
    native = VK_FORMAT_D24_UNORM_S8_UINT;
    vkf_depth_device_setup(&k, &device, NULL);
    assert(vkf_depth_format(&device, native) == native);
    assert(vkf_depth_format(&device, VK_FORMAT_X8_D24_UNORM_PACK32) == VK_FORMAT_D32_SFLOAT);
    native = VK_FORMAT_X8_D24_UNORM_PACK32;
    vkf_depth_device_setup(&k, &device, NULL);
    if (argc == 1 || !strcmp(argv[1], "queries")) {
        check_queries(native, native);
        check_queries(VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT);
        check_queries(bc.format, bc.host);
        if (argc > 1)
            return 0;
    }
    const VkImageUsageFlags src = VK_IMAGE_USAGE_TRANSFER_SRC_BIT, dst = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    assert(make_image(VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT, src) == VK_ERROR_FORMAT_NOT_SUPPORTED);
    assert(make_image(bc.format, bc.host, src) == VK_ERROR_FORMAT_NOT_SUPPORTED);
    assert(creates == 0);
    assert(make_image(native, native, src) == VK_SUCCESS);
    assert(make_image(VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT, dst) == VK_SUCCESS);
    assert(make_image(bc.format, bc.host, dst) == VK_SUCCESS);
    assert(make_image(bc.format, bc.host, dst) == VK_SUCCESS);
    check_read(1, VK_IMAGE_ASPECT_DEPTH_BIT, VK_SUCCESS);
    check_read(2, VK_IMAGE_ASPECT_STENCIL_BIT, VK_SUCCESS);
    check_read(2, VK_IMAGE_ASPECT_DEPTH_BIT, VK_ERROR_FORMAT_NOT_SUPPORTED);
    check_read(3, VK_IMAGE_ASPECT_COLOR_BIT, VK_ERROR_FORMAT_NOT_SUPPORTED);
    VkImageCopy regions[2] = { [1].extent = { 4, 4, 1 } };
    rl_ctx c = { .x = { 5, 3, 0, 4, 0, 1, sizeof regions[0] } };
    vkh_vkCmdCopyImage(&c, (uint8_t *)regions);
    assert(copies == 1);
    vkf_depth_forget_image(2);
    free(decoded.items[3]);
    free(decoded.items[4]);
    pthread_mutex_destroy(&device.decode_lock);
    return 0;
}
