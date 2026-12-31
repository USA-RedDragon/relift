#include "../../vkdev.c"

static const char *requested;
static unsigned misses;
static const rlvk_handle adapters[] = {1, 2};

void rl_settings_declare_runtime(void) {}
const char *rl_setting_str(const char *key)
{
    assert(!strcmp(key, "vk.device"));
    return requested;
}
void rl_gpu_caps_add(const char *name) { assert(*name); }
void rl_log(int level, const char *unit, const char *fmt, ...)
{
    (void)level;
    (void)unit;
    (void)fmt;
}
static void miss(const char *name)
{
    assert(name == requested);
    misses++;
}
static rlvk_result RLVK_CALL enumerate(rlvk_handle inst, uint32_t *count, rlvk_handle *out)
{
    (void)inst;
    if (out) {
        assert(*count == 2);
        out[0] = adapters[0];
        out[1] = adapters[1];
    }
    *count = 2;
    return RLVK_SUCCESS;
}
static void RLVK_CALL families(rlvk_handle dev, uint32_t *count, rlvk_queue_family_properties *out)
{
    (void)dev;
    if (out) {
        assert(*count == 1);
        out[0] = (rlvk_queue_family_properties){.queueFlags = RLVK_QUEUE_COMPUTE_BIT, .queueCount = 1};
    }
    *count = 1;
}
static void RLVK_CALL properties(rlvk_handle dev, rlvk_device_properties *out)
{
    strcpy(out->deviceName, dev == adapters[0] ? "Unrelated GPU" : "Fixture rDNA Adapter");
}
static void RLVK_CALL memory(rlvk_handle dev, rlvk_memory_properties *out)
{
    (void)dev;
    (void)out;
}
static rlvk_proc RLVK_CALL gipa(rlvk_handle inst, const char *name)
{
    (void)inst;
    assert(!strcmp(name, "vkGetPhysicalDeviceProperties"));
    return (rlvk_proc)properties;
}
int main(void)
{
    rlvk_dev d = {.gipa = gipa, .vkEnumeratePhysicalDevices = enumerate,
                  .vkGetPhysicalDeviceQueueFamilyProperties = families, .vkGetPhysicalDeviceMemoryProperties = memory};
    rl_vkdev_on_miss(miss);
    requested = "DNA ADa";
    assert(pick_device(&d) && d.phys == adapters[1] && !misses);
    d.phys = 0;
    requested = "not a matching adapter";
    assert(!pick_device(&d) && !d.phys && misses == 1);
    puts("Vulkan device choice checks passed");
    return 0;
}
