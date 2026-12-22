#include "../vk_share.c"
#include <assert.h>

vkf_state vkf;
const vkf_switch_profile vkf_switch = {0};
const char *const vkg_instance_exts[] = {"test-instance-extension", NULL};
static const rlvk_dev fixture = { .instance = 1, .phys = 2, .device = 3 };
static unsigned registrations;

bool rl_vkdev_made(void) { return false; }
void rl_vkdev_want_instance_ext(const char *who, const char *name)
{
    assert(who && strcmp(name, vkg_instance_exts[0]) == 0);
    assert(!g_asked);
    registrations++;
}
void rl_vkdev_require(const char *who, uint32_t version, uint32_t queues, rl_vkdev_hook *hook, void *user)
{
    assert(who && version && queues && hook && !user);
    assert(!g_asked);
    registrations++;
}

bool rl_vkdev_add_ext(rl_vkdev_build *b, const char *name) { (void)b; (void)name; abort(); }
void rl_vkdev_chain(rl_vkdev_build *b, void *head) { (void)b; (void)head; abort(); }

const rlvk_dev *rl_vkdev(void) { return &fixture; }
bool rl_vkdev_same_loader(void *loader) { return loader == NULL; }
void rl_log(int level, const char *tag, const char *fmt, ...)
{
    (void)level;
    (void)tag;
    (void)fmt;
}

int main(void)
{
    vkf_share_ask();
    vkf_share_ask();
    assert(g_asked && registrations == 2);
    g_hook_ran = true;
    VkDeviceCreateInfo ci = {0};
    VkPhysicalDevice pd = (VkPhysicalDevice)(uintptr_t)fixture.phys;
    VkDevice expected = (VkDevice)(uintptr_t)fixture.device;
    vkf_dev first = {0}, second = {0};
    assert(vkf_share_device_fits(pd, &ci));
    assert(vkf_share_device_fits(pd, &ci));
    assert(vkf_share_device_take(&first) == expected && first.shared);
    assert(!vkf_share_device_take(&second) && !second.shared);
    vkf_share_device_done();
    assert(vkf_share_device_take(&second) == expected && second.shared);
    vkf_share_device_done();

    VkInstanceCreateInfo ii = {0};
    VkInstance instance = (VkInstance)(uintptr_t)fixture.instance;
    assert(vkf_share_instance(&ii) == instance);
    assert(!vkf_share_instance(&ii));
    vkf_share_instance_done();
    assert(vkf_share_instance(&ii) == instance);
    vkf_share_instance_done();
    return 0;
}
