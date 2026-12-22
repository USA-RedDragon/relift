#include "../vk_swap.c"
#include <assert.h>

void rl_log(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; }
bool rl_once(uint64_t key) { (void)key; return false; }
rl_config *rl_cfg(void) { static rl_config cfg; return &cfg; }
vkf_state vkf;
hos_process hos;
uint64_t hos_clock_ns(void) { abort(); }
bool rl_vkdev_lost(void) { return false; }

static unsigned fills, live, destroyed, fail_at;
static VkResult idle;
VkResult vkf_device_result(const vkf_dev *d, VkResult result) { (void)d; return result; }
VkResult vkf_device_wait_idle(vkf_dev *d, const vkf_fns *fns, VkDevice dev)
{
    (void)d; (void)fns; (void)dev;
    return idle;
}
void vkf_flip_forget(VkSwapchainKHR sw) { assert(sw); }
void vkf_overlay_free(vkf_overlay *o) { assert(!o); }
vkf_overlay *vkf_overlay_new(VkDevice dev, const vkf_fns *fns, const vkf_dev *d, VkFormat format, VkExtent2D extent,
                             const VkImage *imgs, uint32_t n)
{
    (void)dev; (void)fns; (void)d; (void)format; (void)extent; (void)imgs; (void)n;
    abort();
}
void rl_touchpad_view_size(uint32_t *w, uint32_t *h) { (void)w; (void)h; abort(); }
bool rl_touchpad_wanted(void) { abort(); }
void rl_touchpad_view(uint32_t w, uint32_t h, float p, const int32_t safe[4]) { (void)w; (void)h; (void)p; (void)safe; abort(); }
uint32_t rl_setting_enum(const char *key) { (void)key; return 0; }
int32_t rl_present_mode_choose(uint32_t choice, int32_t base, const int32_t *avail, uint32_t n)
{
    (void)choice; (void)avail; (void)n; return base;
}
bool rl_vi_render_layer(uint64_t *id) { (void)id; return false; }
bool rl_vi_layer_size(uint64_t id, uint32_t *w, uint32_t *h) { (void)id; (void)w; (void)h; return false; }
void vi_get_resolution(uint32_t *w, uint32_t *h) { *w = 800; *h = 600; }

static VkResult VKAPI_PTR caps(VkPhysicalDevice d, VkSurfaceKHR surf, VkSurfaceCapabilitiesKHR *out)
{
    (void)d; (void)surf;
    *out = (VkSurfaceCapabilitiesKHR){ .minImageCount = 17, .currentExtent = { 800, 600 } };
    return VK_SUCCESS;
}
static VkResult VKAPI_PTR formats(VkPhysicalDevice d, VkSurfaceKHR surf, uint32_t *n, VkSurfaceFormatKHR *out)
{
    (void)d; (void)surf; (void)out; *n = 0; return VK_SUCCESS;
}
static VkResult VKAPI_PTR modes(VkPhysicalDevice d, VkSurfaceKHR surf, uint32_t *n, VkPresentModeKHR *out)
{
    (void)d; (void)surf; (void)out; *n = 0; return VK_SUCCESS;
}
static VkResult VKAPI_PTR create(VkDevice d, const VkSwapchainCreateInfoKHR *ci, const VkAllocationCallbacks *a, VkSwapchainKHR *out)
{
    (void)d; (void)a;
    assert(ci->minImageCount >= 17);
    *out = (VkSwapchainKHR)(uintptr_t)(destroyed + 42);
    return VK_SUCCESS;
}
static void VKAPI_PTR destroy(VkDevice d, VkSwapchainKHR sw, const VkAllocationCallbacks *a)
{
    (void)d; (void)a; assert(sw); destroyed++;
}
static VkResult VKAPI_PTR images(VkDevice d, VkSwapchainKHR sw, uint32_t *n, VkImage *out)
{
    (void)d; (void)sw;
    if (!out) {
        *n = fills ? 23 : 18;
        return VK_SUCCESS;
    }
    fills++;
    for (uint32_t i = 0; i < *n; i++)
        out[i] = (VkImage)(uintptr_t)(i + 1);
    return *n == 23 ? VK_SUCCESS : VK_INCOMPLETE;
}
static VkResult VKAPI_PTR semaphore(VkDevice d, const VkSemaphoreCreateInfo *ci, const VkAllocationCallbacks *a, VkSemaphore *out)
{
    (void)d; (void)a; (void)ci;
    if (fail_at && live == fail_at)
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *out = (VkSemaphore)(uintptr_t)++live;
    return VK_SUCCESS;
}
static void VKAPI_PTR drop(VkDevice d, VkSemaphore sem, const VkAllocationCallbacks *a)
{
    (void)d; (void)a; assert(sem && live); live--;
}

static void VKAPI_PTR format_props(VkPhysicalDevice d, VkFormat format, VkFormatProperties *props)
{
    (void)d; (void)format;
    *props = (VkFormatProperties){ .optimalTilingFeatures = VK_FORMAT_FEATURE_BLIT_SRC_BIT };
}
static VkResult VKAPI_PTR guest_image(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *out)
{
    (void)d; (void)a; (void)out;
    assert(ci->extent.width == 1920 && ci->extent.height == 1080);
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

static uint32_t expect_w, expect_h, presented, blits;
bool rl_present_slot_begin(rl_present *p, uint32_t width, uint32_t height, rl_present_slot *slot)
{
    assert(p && width == expect_w && height == expect_h);
    *slot = (rl_present_slot){ .image = 9 };
    return true;
}
void rl_present_slot_end(rl_present *p, const rl_present_slot *slot, uint32_t w, uint32_t h)
{
    assert(p && slot->image == 9 && w == expect_w && h == expect_h);
    presented++;
}
void rl_present_slot_abort(rl_present *p, const rl_present_slot *slot) { (void)p; (void)slot; abort(); }
bool rl_trace_on(void) { return false; }
void rl_trace(char kind, uint64_t a, uint64_t b, uint64_t c) { (void)kind; (void)a; (void)b; (void)c; abort(); }
void vkf_settle(const vkf_dev *d, const vkf_fns *fns, VkQueue q) { (void)d; (void)fns; (void)q; }
int64_t vi_vsync_turn(int64_t now, int64_t *last) { (void)last; return now; }
bool vkf_capture_due_guest(uint64_t *frame, uint64_t *elapsed) { *frame = *elapsed = 0; return false; }
void vkf_capture_queue(const vkf_capture_job *job) { (void)job; abort(); }
void vkf_capture_flush(void) { abort(); }
void vkf_shadow_stats_frame(uint64_t frame) { (void)frame; }
void vkf_decode_stats_frame(uint64_t frame) { (void)frame; }

static VkResult VKAPI_PTR reset(VkCommandBuffer cb, VkCommandBufferResetFlags flags) { (void)cb; (void)flags; return VK_SUCCESS; }
static VkResult VKAPI_PTR begin(VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi) { (void)cb; (void)bi; return VK_SUCCESS; }
static VkResult VKAPI_PTR end(VkCommandBuffer cb) { (void)cb; return VK_SUCCESS; }
static VkResult VKAPI_PTR submit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence fence)
{
    (void)q; (void)fence; assert(n == 1 && si->commandBufferCount == 1); return VK_SUCCESS;
}
static VkResult VKAPI_PTR wait_fence(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t timeout)
{
    (void)d; (void)f; (void)all; (void)timeout; assert(n == 1); return VK_SUCCESS;
}
static void VKAPI_PTR transition(VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst,
                                 VkDependencyFlags dep, uint32_t mn, const VkMemoryBarrier *m, uint32_t bn,
                                 const VkBufferMemoryBarrier *b, uint32_t in, const VkImageMemoryBarrier *im)
{
    (void)cb; (void)src; (void)dst; (void)dep; (void)mn; (void)m; (void)bn; (void)b; (void)in; (void)im;
}
static void VKAPI_PTR blit(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl,
                           uint32_t n, const VkImageBlit *region, VkFilter filter)
{
    (void)cb; (void)src; (void)sl; (void)dl; (void)filter;
    assert(n == 1 && (uintptr_t)dst == 9);
    assert(region->srcOffsets[1].x == (int32_t)expect_w && region->srcOffsets[1].y == (int32_t)expect_h);
    assert(region->dstOffsets[1].x == (int32_t)expect_w && region->dstOffsets[1].y == (int32_t)expect_h);
    blits++;
}

int main(void)
{
    vkf_fns f = { 0 };
    f.f[VKG_vkGetPhysicalDeviceSurfaceCapabilitiesKHR] = (void (*)(void))caps;
    f.f[VKG_vkGetPhysicalDeviceSurfaceFormatsKHR] = (void (*)(void))formats;
    f.f[VKG_vkGetPhysicalDeviceSurfacePresentModesKHR] = (void (*)(void))modes;
    f.f[VKG_vkCreateSwapchainKHR] = (void (*)(void))create;
    f.f[VKG_vkDestroySwapchainKHR] = (void (*)(void))destroy;
    f.f[VKG_vkGetSwapchainImagesKHR] = (void (*)(void))images;
    f.f[VKG_vkCreateSemaphore] = (void (*)(void))semaphore;
    f.f[VKG_vkDestroySemaphore] = (void (*)(void))drop;
    vkf_dev d = { 0 };
    vkf_obj obj = { .dev = &d };
    vkf_swap s = { .dobj = &obj, .fns = &f, .ifns = &f };
    assert(host_create(&s) == VK_SUCCESS);
    assert(fills == 2 && live == 23 && s.host_n == 23);
    uint32_t i = s.host_n - 1;
    assert((uintptr_t)s.host_img[i] == 23 && s.ready[i]);
    assert(host_index_ok(&s, i));
    assert(!host_index_ok(&s, s.host_n) && s.stale);
    idle = VK_ERROR_DEVICE_LOST;
    assert(host_create(&s) == idle && s.host && !destroyed && live == 23);
    idle = VK_SUCCESS;
    fail_at = 19;
    assert(host_create(&s) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    assert(!s.host && !s.host_n && !live && destroyed == 2);
    f.f[VKG_vkGetPhysicalDeviceFormatProperties] = (void (*)(void))format_props;
    f.f[VKG_vkCreateImage] = (void (*)(void))guest_image;
    VkSwapchainCreateInfoKHR ci = { .imageExtent = { 1920, 1080 } };
    s.n = 2;
    s.extent = ci.imageExtent;
    assert(swap_images(&s, &ci) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    assert(s.extent.width == 1920 && s.extent.height == 1080);
    uint32_t crop[2];
    vkf_present_crop(s.extent.width, s.extent.height, 800, 600, crop);
    assert(crop[0] == 800 && crop[1] == 600);
    vkf_present_crop(128, 72, 800, 600, crop);
    assert(crop[0] == 128 && crop[1] == 72);
    f.f[VKG_vkResetCommandBuffer] = (void (*)(void))reset;
    f.f[VKG_vkBeginCommandBuffer] = (void (*)(void))begin;
    f.f[VKG_vkEndCommandBuffer] = (void (*)(void))end;
    f.f[VKG_vkQueueSubmit] = (void (*)(void))submit;
    f.f[VKG_vkWaitForFences] = (void (*)(void))wait_fence;
    f.f[VKG_vkCmdPipelineBarrier] = (void (*)(void))transition;
    f.f[VKG_vkCmdBlitImage] = (void (*)(void))blit;
    s.pres = (rl_present *)1;
    bool submitted = false;
    expect_w = 800;
    expect_h = 600;
    assert(present_slot(&s, NULL, &(VkSubmitInfo){ 0 }, 0, &submitted) == VK_SUCCESS);
    assert(submitted && presented == 1 && blits == 1);
    assert(s.extent.width == 1920 && s.extent.height == 1080);
    s.extent = (VkExtent2D){ 128, 72 };
    expect_w = 128;
    expect_h = 72;
    assert(present_slot(&s, NULL, &(VkSubmitInfo){ 0 }, 1, &submitted) == VK_SUCCESS);
    assert(presented == 2 && blits == 2);
    return 0;
}
