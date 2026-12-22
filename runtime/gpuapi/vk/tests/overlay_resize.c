#include "../vk_overlay.c"
#include <assert.h>

static bool idle, menu_open;
static unsigned destroys, creates, waits, menu_reads;

static bool wait_slots(void *arg)
{
    waits++;
    return *(const bool *)arg;
}

int rl_menu_state(void) { return menu_open ? RL_MENU_SETTINGS : RL_MENU_CLOSED; }
const uint8_t *rl_menu_pixels_for_vulkan(const char *adapter, uint32_t *w, uint32_t *h, int32_t dirty[4])
{
    assert(!strcmp(adapter, "Forwarded Vulkan adapter"));
    menu_reads++;
    (void)w;
    (void)h;
    (void)dirty;
    return NULL;
}
uint64_t rl_clock_ns(void) { return 0; }
bool rl_touchpad_tick(uint64_t now_ns) { return now_ns != 0; }
const uint8_t *rl_touchpad_pixels(uint32_t *w, uint32_t *h, int32_t dirty[4])
{
    static const uint8_t pixels[16] = {0};
    *w = *h = 2;
    memcpy(dirty, (int32_t[]){0, 0, 2, 2}, sizeof(int32_t) * 4);
    return pixels;
}

static void VKAPI_PTR destroy_image(VkDevice d, VkImage img, const VkAllocationCallbacks *a)
{
    (void)d;
    (void)img;
    (void)a;
    assert(idle);
    destroys++;
}

static VkResult VKAPI_PTR reject_image(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *img)
{
    (void)d;
    (void)a;
    (void)img;
    assert(ci->extent.width == 2 && ci->extent.height == 2);
    creates++;
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

int main(void)
{
    vkf_fns fns = {.f = {[VKG_vkDestroyImage] = (void (*)(void))destroy_image,
                         [VKG_vkCreateImage] = (void (*)(void))reject_image}};
    VkImage old = (VkImage)(uintptr_t)1;
    vkf_overlay o = {.fns = &fns, .n = 1, .iw = 1, .ih = 1, .img = old, .ready = true};
    assert(!vkf_overlay_record(&o, NULL, 0, 0, NULL, wait_slots, &idle));
    assert(o.img == old && !destroys && !creates);
    assert(waits == 1);
    idle = true;
    assert(!vkf_overlay_record(&o, NULL, 0, 0, NULL, wait_slots, &idle));
    assert(o.img == NULL && destroys == 1 && creates == 1 && waits == 2);
    vkf_dev dev = {.host_name = "Forwarded Vulkan adapter"};
    o.d = &dev;
    menu_open = true;
    assert(!vkf_overlay_record(&o, NULL, 0, 0, NULL, wait_slots, &idle));
    assert(menu_reads == 1);
    return 0;
}
