#include "../../vkdev.c"

static const char *surface, *swap;
static bool supported;
static const char *const *extensions(void)
{
    static const char *want[] = { "VK_KHR_surface", NULL };
    return want;
}

static int32_t create_surface(rl_window *w, void *i, uint64_t *s)
{
    (void)w; (void)i; (void)s;
    return -1;
}
const rl_window_backend *rl_window_backend_current(void)
{
    static const rl_window_backend backend = { .vulkan_extensions = extensions, .vulkan_surface = create_surface };
    return &backend;
}
bool rl_capture_tool(void) { return false; }

static rlvk_result instance_list(const char *layer, uint32_t *n, rlvk_extension_properties *out)
{
    (void)layer;
    *n = 3;
    if (out) {
        strcpy(out[0].extensionName, "VK_KHR_surface");
        strcpy(out[1].extensionName, "VK_KHR_get_surface_capabilities2");
        strcpy(out[2].extensionName, surface);
    }
    return 0;
}

static rlvk_result device_list(rlvk_handle phys, const char *layer, uint32_t *n, rlvk_extension_properties *out)
{
    (void)phys; (void)layer;
    *n = 1;
    if (out)
        strcpy(out->extensionName, swap);
    return 0;
}

static void query(rlvk_handle phys, features2 *f)
{
    (void)phys;
    present_feature *feature = f->next;
    assert(feature->sType == 1000275000);
    feature->enabled = supported;
}

static rlvk_proc RLVK_CALL lookup(rlvk_handle instance, const char *name)
{
    (void)instance;
    if (!strcmp(name, "vkEnumerateInstanceExtensionProperties")) return (rlvk_proc)instance_list;
    if (!strcmp(name, "vkGetPhysicalDeviceFeatures2")) return (rlvk_proc)query;
    return NULL;
}
int main(void)
{
    for (int i = 0; i < 4; ++i) {
        supported = i & 1;
        surface = i < 2 ? "VK_EXT_surface_maintenance1" : "VK_KHR_surface_maintenance1";
        swap = i < 2 ? "VK_EXT_swapchain_maintenance1" : "VK_KHR_swapchain_maintenance1";
        const char *instance[MAX_INSTANCE_EXTS], *device[1];
        rlvk_dev d = { .gipa = lookup, .vkEnumerateDeviceExtensionProperties = device_list,
                       .instance_exts = instance, .instance_api = RLVK_API_VERSION_1_1 };
        d.ninstance_exts = instance_exts(lookup, instance, &d.surfaces);
        assert(d.ninstance_exts == 3 && d.surfaces);
        rl_vkdev_build b = { .exts = device, .max_exts = 1 };
        assert(add_present_fences(&d, &b) == supported);
        const present_feature *feature = b.pnext;
        if (supported) {
            assert(b.nexts == 1 && !strcmp(device[0], swap));
            assert(feature && feature->sType == 1000275000 && feature->enabled);
        } else
            assert(!b.nexts && !feature);
    }
}