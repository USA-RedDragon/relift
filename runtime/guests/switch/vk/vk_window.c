/**
 * @file vk_window.c
 * @brief The player side of the forwarding layer: the window surface
 * provider for VK_NN_vi_surface and the loader hook that starts the layer and
 * links guest modules to it.
 *
 * Each vi layer the guest presents on gets one host window, opened at the
 * layer's size when the guest makes its first surface on it. The guest
 * passes an nn::vi::NativeWindowHandle, whose layout is the SDK's; the
 * provider maps a handle it has not seen to the layer the guest opened or
 * created last (rl_vi_render_layer) and remembers the pair. Window close and
 * focus go to am; resizes only bump the window's generation, which the
 * swapchain code (vk_swap.c) follows.
 */
#include "am.h"
#include "vi.h"
#include "vkf.h"
#include "present.h"

#include <relift/window.h>

#include <stdlib.h>

#define MAX_LAYERS 16u
#define MAX_SURFACES 64u
#define MAP_WINDOW_39 (8ull << 30)
#define MAP_WINDOW_36 (2ull << 30)
#define MAP_ALIGN (2ull << 20)

typedef struct vkw_layer {
    uint64_t layer;
    rl_window *win;
    uint32_t width, height, surfaces;
} vkw_layer;

typedef struct vkw_surface {
    void *instance;
    uint64_t surface;
    uint64_t guest_window;
    vkw_layer *layer;
} vkw_surface;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static vkw_layer g_layers[MAX_LAYERS];
static vkw_surface g_surfaces[MAX_SURFACES];
static uint32_t g_nsurfaces;

static vkw_layer *layer_of_window(uint64_t guest_window)
{
    for (uint32_t i = g_nsurfaces; i-- > 0;)
        if (g_surfaces[i].guest_window == guest_window)
            return g_surfaces[i].layer;
    return NULL;
}

static vkw_layer *layer_open(const rl_window_backend *b, uint64_t layer)
{
    vkw_layer *free_layer = NULL;
    for (uint32_t i = 0; i < MAX_LAYERS; i++) {
        vkw_layer *l = &g_layers[i];
        if (l->win && l->layer == layer)
            return l;
        if (!l->win && !free_layer)
            free_layer = l;
    }
    if (!free_layer)
        return NULL;
    uint32_t w, h;
    if (!rl_vi_layer_size(layer, &w, &h))
        vi_get_resolution(&w, &h);
    rl_window *win = b->open("relift", w, h);
    if (!win)
        return NULL;
    *free_layer = (vkw_layer){ .layer = layer, .win = win, .width = w, .height = h };
    rl_log(RL_LOG_INFO, "vk", "vi layer %llu shows in a %ux%u %s window", (unsigned long long)layer, w, h, b->name);
    return free_layer;
}

static rl_window *layer_retire(vkw_layer *l)
{
    if (l->surfaces)
        return NULL;
    rl_window *win = l->win;
    *l = (vkw_layer){ 0 };
    return win;
}

static int32_t window_create(void *user, void *host_instance, void *gipa, uint64_t guest_window, uint64_t *surface)
{
    (void)user;
    (void)gipa;
    const rl_window_backend *b = rl_window_backend_current();
    if (!b)
        return VK_ERROR_INITIALIZATION_FAILED;
    int32_t r = VK_ERROR_INITIALIZATION_FAILED;
    rl_window *close = NULL;
    pthread_mutex_lock(&g_lock);
    if (g_nsurfaces < MAX_SURFACES) {
        vkw_layer *l = layer_of_window(guest_window);
        if (!l) {
            uint64_t layer = 0;
            rl_vi_render_layer(&layer);
            l = layer_open(b, layer);
        }
        if (l) {
            if (b == rl_offscreen_backend()) {
                *surface = vkf_virtual_surface();
                r = VK_SUCCESS;
            } else {
                r = l->win->b->vulkan_surface(l->win, host_instance, surface);
            }
            if (r == VK_SUCCESS) {
                g_surfaces[g_nsurfaces++] = (vkw_surface){ host_instance, *surface, guest_window, l };
                l->surfaces++;
            } else {
                close = layer_retire(l);
            }
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (close)
        close->b->close(close);
    return r;
}

static void window_release(void *user, void *host_instance, uint64_t surface)
{
    (void)user;
    rl_window *close = NULL;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = g_nsurfaces; i-- > 0;)
        if (g_surfaces[i].surface == surface && g_surfaces[i].instance == host_instance) {
            vkw_layer *l = g_surfaces[i].layer;
            g_nsurfaces--;
            memmove(&g_surfaces[i], &g_surfaces[i + 1], (g_nsurfaces - i) * sizeof g_surfaces[0]);
            g_surfaces[g_nsurfaces] = (vkw_surface){ 0 };
            l->surfaces--;
            close = layer_retire(l);
            break;
        }
    pthread_mutex_unlock(&g_lock);
    if (close)
        close->b->close(close);
}

static void window_extent(void *user, uint64_t surface, uint32_t guest[2], uint32_t host[2], uint64_t *generation)
{
    (void)user;
    vi_get_resolution(&guest[0], &guest[1]);
    host[0] = guest[0];
    host[1] = guest[1];
    *generation = 0;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = g_nsurfaces; i-- > 0;)
        if (g_surfaces[i].surface == surface) {
            vkw_layer *l = g_surfaces[i].layer;
            if (l->layer && !rl_vi_layer_size(l->layer, &guest[0], &guest[1])) {
                guest[0] = l->width;
                guest[1] = l->height;
            }
            l->win->b->size(l->win, &host[0], &host[1]);
            *generation = __atomic_load_n(&l->win->generation, __ATOMIC_ACQUIRE);
            break;
        }
    pthread_mutex_unlock(&g_lock);
}

static int32_t window_recreate(void *user, void *host_instance, void *gipa, uint64_t surface, uint64_t *fresh)
{
    (void)user;
    (void)gipa;
    pthread_mutex_lock(&g_lock);
    int32_t r = VK_ERROR_SURFACE_LOST_KHR;
    for (uint32_t i = g_nsurfaces; i-- > 0;)
        if (g_surfaces[i].surface == surface && g_surfaces[i].instance == host_instance) {
            rl_window *win = g_surfaces[i].layer->win;
            r = win->b->vulkan_surface(win, host_instance, fresh) == VK_SUCCESS ? VK_SUCCESS : VK_NOT_READY;
            break;
        }
    pthread_mutex_unlock(&g_lock);
    return r;
}

static struct rl_present *window_presenter(void *user, uint64_t surface)
{
    (void)user;
    rl_window *win = NULL;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = g_nsurfaces; i-- > 0 && !win;)
        if (g_surfaces[i].surface == surface)
            win = g_surfaces[i].layer->win;
    struct rl_present *p = rl_window_presenter(win);
    pthread_mutex_unlock(&g_lock);
    return p;
}

static rl_vk_surface_provider g_window_provider = {
    .create = window_create,
    .release = window_release,
    .extent = window_extent,
    .recreate = window_recreate,
    .presenter = window_presenter,
};

const rl_vk_surface_provider *rl_vk_window_surfaces(void)
{
    const rl_window_backend *b = rl_window_backend_current();
    if (!b || !b->vulkan_extensions || !b->vulkan_surface)
        return NULL;
    g_window_provider.instance_extensions = b->vulkan_extensions();
    g_window_provider.offscreen = b == rl_offscreen_backend();
    return g_window_provider.instance_extensions ? &g_window_provider : NULL;
}

static bool g_up;
static _Thread_local bool staging;

static void publish_vk(void *data)
{
    (void)data;
    staging = false;
    __atomic_store_n(&g_up, true, __ATOMIC_RELEASE);
}

static void discard_vk(void *data)
{
    (void)data;
    staging = false;
    rl_vk_shutdown();
}

static bool ready(void)
{
    bool up = __atomic_load_n(&g_up, __ATOMIC_ACQUIRE);
    rl_startup_read_barrier();
    return staging || up;
}

static int hook_vm_set(void *user, uint64_t addr, uint64_t size, uint32_t perm, int content)
{
    (void)user;
    return rl_hos_reserved_set(addr, size, perm, content);
}

static uint64_t hook_writable_below(void *user, uint64_t addr)
{
    (void)user;
    return hos_writable_below(addr);
}

static uint64_t missing_native_proc(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_guest_fatal(c, "vk", "call to an unsupported Vulkan command slot");
    return RL_PENDING;
}

static int hook_start(void *user, uint64_t *code_free)
{
    (void)user;
    uint64_t bytes = (rl_vk_thunk_bytes() + HOS_PAGE - 1) & ~(HOS_PAGE - 1);
    uint64_t thunks = *code_free;
    bool native = hos.vm.native_exec;
    if (native)
        thunks = (thunks + RL_NATIVE_BANK_SIZE - 1) & ~(uint64_t)(RL_NATIVE_BANK_SIZE - 1);
    uint64_t map_size = hos.lay.bits == 39 ? MAP_WINDOW_39 : MAP_WINDOW_36, map_base = 0;
    if ((!native && rl_hos_reserve_at(thunks, bytes) != KR_SUCCESS) ||
        rl_hos_reserve(map_size, MAP_ALIGN, &map_base) != KR_SUCCESS) {
        rl_log(RL_LOG_WARN, "vk", "no guest address space for Vulkan forwarding; the guest's own Vulkan runs");
        return 0;
    }
    const rl_window_backend *b = rl_window_backend_current();
    const rl_vk_surface_provider *surfaces = rl_vk_window_surfaces();
    rl_vk_config cfg = {
        .thunk_base = thunks,
        .vm = &hos.vm,
        .map_base = map_base,
        .map_size = map_size,
        .map_mode = RL_VK_MAP_AUTO,
        .vm_set = hook_vm_set,
        .writable_below = hook_writable_below,
        .surfaces = surfaces ? surfaces : rl_vk_headless_surfaces(),
        .gipa = surfaces && b->vulkan_gipa ? b->vulkan_gipa() : NULL,
    };
    if (!native)
        *code_free += bytes;
    if (rl_vk_init(&cfg) != 0) {
        rl_log(RL_LOG_WARN, "vk", "no host Vulkan; the guest's own Vulkan runs");
        return 0;
    }
    const rl_unit *u = rl_vk_unit();
    if (native) {
        static rl_fn_entry entries[VKG_COUNT];
        _Static_assert(VKG_COUNT <= 1024, "Vulkan commands fit in one native bank");
        for (uint32_t i = 0; i < VKG_COUNT; i++)
            entries[i] = (rl_fn_entry){thunks + 4u * i, 4, RL_FN_OVERRIDE, missing_native_proc};
        for (uint32_t i = 0; i < u->fn_count; i++)
            entries[(u->fns[i].guest_addr - thunks) / 4] = u->fns[i];
        if (rl_switch_native_bank(code_free, entries, VKG_COUNT) != thunks) {
            rl_vk_shutdown();
            return -1;
        }
    }
    rl_startup *tx = rl_startup_current();
    if (tx) {
        if (rl_startup_defer(tx, publish_vk, discard_vk, NULL) != 0) {
            rl_vk_shutdown();
            return -1;
        }
        if (rl_startup_units(tx, &u, 1) != 0)
            return -1;
        staging = true;
    } else if (rl_units_register(&u, 1) != 0) {
        rl_vk_shutdown();
        return -1;
    } else {
        publish_vk(NULL);
    }
    rl_log(RL_LOG_INFO, "vk", "Vulkan forwarding up: thunks at 0x%llx, mapped memory at 0x%llx, %s surfaces",
           (unsigned long long)cfg.thunk_base, (unsigned long long)map_base, surfaces ? b->name : "headless");
    return 0;
}

static uint64_t hook_import(void *user, const char *symbol)
{
    (void)user;
    return ready() ? rl_vk_guest_addr(symbol) : 0;
}

static rl_fn hook_replace(void *user, const char *symbol)
{
    (void)user;
    return ready() && !vkf_swap_unsupported(symbol) ? rl_vk_import(symbol) : NULL;
}

static int hook_wants(void *user, const char *symbol)
{
    (void)user;
    return !strcmp(symbol, "vkGetInstanceProcAddr") || !strcmp(symbol, "vkGetDeviceProcAddr");
}

static const rl_switch_hook g_hook = {
    .name = "vulkan-forwarding",
    .start = hook_start,
    .import = hook_import,
    .replace = hook_replace,
    .wants = hook_wants,
};

const rl_switch_hook *rl_vk_switch_hook(void) { return &g_hook; }

__attribute__((constructor)) static void register_hook(void) { (void)rl_switch_register_auto_hook(&g_hook); }
