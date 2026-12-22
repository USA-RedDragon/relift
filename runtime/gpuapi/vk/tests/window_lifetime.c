#include "vkf.h"
#define rl_switch_register_auto_hook(h) 0
#include "vk_window.c"
#include "vk_wsi.c"
#include "srv_vi.c"
#include <assert.h>

#include "call_fixture.h"

static unsigned opened, closed, destroyed;
static uint64_t serial;
static const rl_window_backend backend;
static rl_window native = { .b = &backend, .generation = 23 };
static uint32_t width = 640;
static bool fail;
bool rl_vi_render_layer(uint64_t *id) { *id = 7; return true; }
bool rl_vi_layer_size(uint64_t id, uint32_t *w, uint32_t *h) { assert(id == 7); *w = width; *h = 480; return true; }
static bool docked, capped;
void rl_am_cap_display(uint32_t *w, uint32_t *h)
{
    if (capped && *h > 720) {
        *w = 1280;
        *h = 720;
    }
}
bool rl_am_is_docked(void) { return docked; }
static rl_window *open_window(const char *name, uint32_t w, uint32_t h)
{
    assert(name && w == width && h == 480); opened++; return &native;
}
static void close_window(rl_window *win) { assert(win == &native); closed++; }
static void size(rl_window *win, uint32_t *w, uint32_t *h) { assert(win == &native); *w = 900; *h = 700; }
static int32_t surface(rl_window *win, void *inst, uint64_t *out)
{
    assert(win == &native && inst);
    *out = ++serial;
    return fail ? VK_ERROR_INITIALIZATION_FAILED : VK_SUCCESS;
}
static const char *const *extensions(void)
{
    static const char *const exts[] = { VK_KHR_SURFACE_EXTENSION_NAME, NULL };
    return exts;
}
static const rl_window_backend backend = {
    .name = "test", .open = open_window, .close = close_window, .size = size, .vulkan_extensions = extensions,
    .vulkan_surface = surface,
};
static const rl_window_backend virtual_backend = {
    .name = "virtual", .open = open_window, .close = close_window, .size = size, .vulkan_extensions = extensions,
    .vulkan_surface = surface,
};
static const rl_window_backend *current = &backend;
const rl_window_backend *rl_window_backend_current(void) { return current; }
const rl_window_backend *rl_offscreen_backend(void) { return &virtual_backend; }
rl_present *rl_window_presenter(rl_window *win) { (void)win; return NULL; }
static void VKAPI_PTR destroy(VkInstance inst, VkSurfaceKHR handle, const VkAllocationCallbacks *alloc)
{
    assert(inst && handle && !alloc);
    destroyed++;
}
static void release(uint64_t handle)
{
    rl_ctx c = { 0 };
    c.x[0] = 1;
    c.x[1] = handle;
    vkh_vkDestroySurfaceKHR(&c, NULL);
}

int main(void)
{
    table.f[VKG_vkDestroySurfaceKHR] = (void (*)(void))destroy;
    vkf.cfg.surfaces = &g_window_provider;
    uint64_t a, b, generation;
    uint32_t guest[2], host[2];
    assert(window_create(NULL, (void *)1, NULL, 9, &a) == VK_SUCCESS);
    assert(window_create(NULL, (void *)1, NULL, 9, &b) == VK_SUCCESS);
    assert(a != b && opened == 1);
    release(a);
    window_extent(NULL, a, guest, host, &generation);
    assert(!generation && destroyed == 1 && !closed);
    window_extent(NULL, b, guest, host, &generation);
    assert(generation == 23 && host[0] == 900 && guest[0] == width);
    width = 854;
    window_extent(NULL, b, guest, host, &generation);
    assert(guest[0] == width && host[0] == 900);
    release(b);
    vi_get_resolution(&guest[0], &guest[1]);
    assert(guest[0] == 1280 && guest[1] == 720);
    docked = true;
    vi_get_resolution(&guest[0], &guest[1]);
    assert(guest[0] == 1920 && guest[1] == 1080);
    capped = true;
    vi_get_resolution(&guest[0], &guest[1]);
    assert(guest[0] == 1280 && guest[1] == 720);
    rl_vi_set_resolution(1600, 900);
    docked = false;
    vi_get_resolution(&guest[0], &guest[1]);
    assert(guest[0] == 1600 && guest[1] == 900);
    assert(closed == 1);
    for (unsigned i = 0; i <= MAX_SURFACES; i++) {
        assert(window_create(NULL, (void *)1, NULL, 9, &a) == VK_SUCCESS);
        release(a);
    }
    fail = true;
    assert(window_create(NULL, (void *)1, NULL, 9, &a) < 0);
    assert(opened == closed && destroyed == MAX_SURFACES + 3);
    fail = false;
    current = &virtual_backend;
    vkf.cfg.surfaces = rl_vk_window_surfaces();
    assert(vkf.cfg.surfaces && vkf.cfg.surfaces->offscreen);
    uint64_t driver_surfaces = serial;
    unsigned driver_destroys = destroyed;
    assert(window_create(NULL, (void *)1, NULL, 9, &a) == VK_SUCCESS);
    assert(window_create(NULL, (void *)1, NULL, 9, &b) == VK_SUCCESS);
    assert(a != b && serial == driver_surfaces && opened == closed + 1);
    release(a);
    assert(destroyed == driver_destroys && opened == closed + 1);
    release(b);
    assert(destroyed == driver_destroys && opened == closed);
    return 0;
}
