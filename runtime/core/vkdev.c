/**
 * @file vkdev.c
 * @brief The core's shared Vulkan device (vkdev.h).
 */
#include "gpucaps.h"
#include "vkdev.h"
#include "metalfx.h"
#include <relift/finish.h>

#include <relift/settings.h>
#include <relift/window.h>

#include "capture.h"
#include "core.h"
#include "gpu_floor.h"
#include "gpu_hold.h"
#include "lowlat.h"
#include "hostlib.h"
#include "fsr4.h"
#include "xess.h"
#include "hwprofile_int.h"
#include "present.h"

#include <assert.h>
#include <ctype.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_INSTANCE_EXTS 48
#define MAX_WANTED_INSTANCE_EXTS 32

/** @brief VkPhysicalDeviceProperties up to the device name; rest covers the remainder of the real structure. */
typedef struct rlvk_device_properties {
    uint32_t apiVersion, driverVersion, vendorID, deviceID;
    int32_t deviceType;
    char deviceName[256];
    uint8_t pipelineCacheUUID[16];
    uint64_t rest[128];
} rlvk_device_properties;

typedef void(RLVK_CALL *rlvk_props_fn)(rlvk_handle, rlvk_device_properties *);

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_queue = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_guest_queue = PTHREAD_MUTEX_INITIALIZER;
static rlvk_dev g_dev;
/* Like the queue locks, loss belongs to the singleton, not a copy of its dispatch table. */
static atomic_bool g_device_lost, g_device_ready;
/* A tracked shadow fault cannot take the pthread reader (it may have
 * interrupted its writer). Close admission, then drain short byte merges
 * before publishing loss. The high bit stays set for the process lifetime. */
#define SHADOW_CLOSED (1u << 31)
static atomic_uint shadow_state;

bool rl_vkdev_shadow_begin(void)
{
    unsigned state = atomic_load_explicit(&shadow_state, memory_order_relaxed);
    while (!(state & SHADOW_CLOSED)) {
        if (atomic_compare_exchange_weak_explicit(&shadow_state, &state, state + 1,
                                                  memory_order_acquire, memory_order_relaxed))
            return true;
    }
    return false;
}

void rl_vkdev_shadow_end(void) { atomic_fetch_sub_explicit(&shadow_state, 1, memory_order_release); }

static pthread_rwlock_t g_readback = PTHREAD_RWLOCK_INITIALIZER;

rlvk_result rl_vkdev_result(rlvk_result result)
{
    if (result == RLVK_ERROR_DEVICE_LOST && !rl_vkdev_lost()) {
        int err = pthread_rwlock_wrlock(&g_readback);
        if (err) {
            rl_log(RL_LOG_ERROR, "vulkan", "cannot serialize device loss with readback (rwlock error %d)", err);
            rl_stop("vulkan", "cannot serialize device loss with readback (rwlock error %d)", err);
        }
        atomic_fetch_or_explicit(&shadow_state, SHADOW_CLOSED, memory_order_acq_rel);
        while (atomic_load_explicit(&shadow_state, memory_order_acquire) != SHADOW_CLOSED) {
        }
        atomic_store_explicit(&g_device_lost, true, memory_order_release);
        pthread_rwlock_unlock(&g_readback);
    }
    return result;
}

bool rl_vkdev_lost(void)
{
    return atomic_load_explicit(&g_device_lost, memory_order_acquire);
}

/* Immutable after singleton creation. The core, GX2, NVN, the generated
 * forwarding tables and proc-address aliases all get the same trampolines.
 * Do not call rl_vkdev() here: instance hooks run under its creation lock. */
static rlvk_gipa_fn driver_instance, driver_device;

static _Atomic(rlvk_handle) shared_instance;
static rlvk_proc RLVK_CALL checked_gipa(rlvk_handle instance, const char *name);

bool rl_vkdev_same_loader(void *loader) { return loader == (void *)(uintptr_t)checked_gipa; }

void *rl_vkdev_wrap_loader(void *raw)
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    if (!raw)
        return NULL;
    pthread_mutex_lock(&lock);
    if (!driver_instance)
        driver_instance = (rlvk_gipa_fn)raw;
    bool same = driver_instance == (rlvk_gipa_fn)raw;
    pthread_mutex_unlock(&lock);
    return same ? (void *)(uintptr_t)checked_gipa : NULL;
}

/* A cached instance entry can outlive device selection. Publish ownership
 * only after filling the device table and fetching both queues respectively.
 * Foreign handles must go through the loader's instance trampoline, never
 * through a device-specific pointer (even on the same physical device). */
static _Atomic(rlvk_handle) shared_device;
static atomic_bool queues_ready;

static bool owns_queue(rlvk_handle q)
{
    return atomic_load_explicit(&queues_ready, memory_order_acquire) && (q == g_dev.queue || q == g_dev.guest_queue);
}

static bool owns_device(rlvk_handle d)
{
    return d == atomic_load_explicit(&shared_device, memory_order_acquire);
}

#define CHECKED_COMMANDS(X)                                                                                          \
    X(QueueSubmit, owns_queue(q), (rlvk_handle q, uint32_t n, const rlvk_submit_info *info, rlvk_handle f),         \
      (q, n, info, f))                                                                                              \
    X(QueueSubmit2KHR, owns_queue(q), (rlvk_handle q, uint32_t n, const void *info, rlvk_handle f), (q, n, info, f)) \
    X(QueueSubmit2, owns_queue(q), (rlvk_handle q, uint32_t n, const void *info, rlvk_handle f), (q, n, info, f))    \
    X(WaitForFences, owns_device(d), (rlvk_handle d, uint32_t n, const rlvk_handle *f, uint32_t all, uint64_t t),      \
      (d, n, f, all, t))                                                                                            \
    X(QueueWaitIdle, owns_queue(q), (rlvk_handle q), (q))                                                            \
    X(DeviceWaitIdle, owns_device(d), (rlvk_handle d), (d))                                                          \
    X(GetFenceStatus, owns_device(d), (rlvk_handle d, rlvk_handle f), (d, f))                                        \
    X(WaitForPresentKHR, owns_device(d), (rlvk_handle d, rlvk_handle s, uint64_t id, uint64_t t), (d, s, id, t))     \
    X(WaitSemaphoresKHR, owns_device(d), (rlvk_handle d, const void *info, uint64_t t), (d, info, t))                \
    X(WaitSemaphores, owns_device(d), (rlvk_handle d, const void *info, uint64_t t), (d, info, t))

#define REPORT(name, owned, args, call)                                                                              \
    static rlvk_result(RLVK_CALL *driver_##name) args;                                                               \
    static rlvk_result RLVK_CALL checked_##name args                                                                 \
    {                                                                                                                \
        if (!(owned)) {                                                                                              \
            rlvk_handle inst = atomic_load_explicit(&shared_instance, memory_order_acquire);                         \
            rlvk_result(RLVK_CALL *fn) args = (rlvk_result(RLVK_CALL *) args)driver_instance(inst, "vk" #name);      \
            return fn ? fn call : RLVK_ERROR_EXTENSION_NOT_PRESENT;                                                  \
        }                                                                                                            \
        return rl_vkdev_result(driver_##name ? driver_##name call : RLVK_ERROR_EXTENSION_NOT_PRESENT);               \
    }
CHECKED_COMMANDS(REPORT)
#undef REPORT

static void load_checked(rlvk_handle dev)
{
#define LOAD(name, owned, args, call) driver_##name = (rlvk_result(RLVK_CALL *) args)driver_device(dev, "vk" #name);
    CHECKED_COMMANDS(LOAD)
#undef LOAD
    if (!driver_QueueSubmit2)
        driver_QueueSubmit2 = driver_QueueSubmit2KHR;
    if (!driver_WaitSemaphores)
        driver_WaitSemaphores = driver_WaitSemaphoresKHR;
    atomic_store_explicit(&shared_device, dev, memory_order_release);
}

static rlvk_proc RLVK_CALL checked_gdpa(rlvk_handle dev, const char *name);

static rlvk_proc checked_proc(const char *name, rlvk_proc proc, bool instance)
{
    if (!proc)
        return NULL;
    if (!strcmp(name, "vkGetInstanceProcAddr"))
        return (rlvk_proc)checked_gipa;
    if (!strcmp(name, "vkGetDeviceProcAddr"))
        return (rlvk_proc)checked_gdpa;
    /* NVN resolves instance commands before device creation. Device users
     * must still see NULL for unsupported optional commands. */
#define RESOLVE(cmd, owned, args, call)                                                                              \
    if (!strcmp(name, "vk" #cmd))                                                                                    \
        return instance || driver_##cmd ? (rlvk_proc)checked_##cmd : NULL;
    CHECKED_COMMANDS(RESOLVE)
#undef RESOLVE
    return proc;
}
#undef CHECKED_COMMANDS

static rlvk_proc RLVK_CALL checked_gipa(rlvk_handle instance, const char *name)
{
    rlvk_proc proc = driver_instance(instance, name);
    /* Independent instances have their own layer chains. Never let a
     * recursive instance lookup escape the public resolver, though. */
    if (instance != atomic_load_explicit(&shared_instance, memory_order_acquire) &&
        strcmp(name, "vkGetInstanceProcAddr"))
        return proc;
    return checked_proc(name, proc, true);
}

static rlvk_proc RLVK_CALL checked_gdpa(rlvk_handle dev, const char *name)
{
    rlvk_proc proc = driver_device(dev, name);
    /* A forwarding instance may create an independent device. */
    if (!owns_device(dev) && strcmp(name, "vkGetInstanceProcAddr") && strcmp(name, "vkGetDeviceProcAddr"))
        return proc;
    return checked_proc(name, proc, false);
}

static bool g_tried, g_ok;
static int g_probe_status = -1;
/* Retired resources belong to the process-wide device, not the caller that
 * could not prove completion. Insertion cannot fail under memory pressure. */
static pthread_mutex_t g_reaper_lock = PTHREAD_MUTEX_INITIALIZER;
static rlvk_retired *g_reaper;
static bool g_reaper_registered;
/* Device creation runs once under g_lock. Keep vendor requirements alive through vkCreateDevice. */
static xe_requirements g_xe;
static xe_candidate g_xe_candidate;
static bool g_xe_enabled;
static char g_xe_why[256];
static bool g_f4_enabled;
static char g_f4_why[256];
/* The frame generation libraries negotiated at device creation: FSR 4's, then DLSS's. */
static bool g_fg_enabled[2];
static char g_fg_why[2][256];

#define MAX_REQUIRES 8
#define MAX_DEVICE_EXTS 160

typedef struct require {
    const char *who;
    uint32_t api, queue_flags;
    rl_vkdev_hook *hook;
    void *user;
} require;

static require g_req[MAX_REQUIRES];
static uint32_t g_nreq;
static bool g_shared_queue;
/** @brief Why a window backend that draws through Vulkan got no swapchains, for the warning; NULL when it did. */
static const char *g_no_surface;
/** @brief The instance was made with VK_EXT_debug_utils (rlvk_dev.debug_utils). */
static bool g_debug_utils;
static const char *g_want_inst[MAX_WANTED_INSTANCE_EXTS];
static uint32_t g_nwant_inst;
/** @brief The extension lists the instance and the device were made with (rlvk_dev points at them). */
static const char *g_inst_exts[MAX_INSTANCE_EXTS];
static const char *g_dev_exts[MAX_DEVICE_EXTS];

static bool fail(const char *what, rlvk_result r)
{
    rl_vkdev_result(r);
    rl_log(RL_LOG_WARN, "vulkan", "the core's Vulkan device is off: %s failed (VkResult %d)", what, (int)r);
    return false;
}

static bool unavailable(const char *why)
{
    g_probe_status = 0;
    rl_log(RL_LOG_WARN, "vulkan", "the core's Vulkan device is off: %s", why);
    return false;
}

static int device_rank(int32_t type)
{
    static const int rank[] = { 4, 1, 0, 2, 3 };
    return type >= 0 && type <= 4 ? rank[type] : 5;
}

static bool has_device_ext(rlvk_dev *d, rlvk_handle phys, const char *name)
{
    uint32_t n = 0;
    if (d->vkEnumerateDeviceExtensionProperties(phys, NULL, &n, NULL) != RLVK_SUCCESS || !n)
        return false;
    rlvk_extension_properties *e = calloc(n, sizeof *e);
    if (!e)
        return false;
    bool found = false;
    if (d->vkEnumerateDeviceExtensionProperties(phys, NULL, &n, e) >= RLVK_SUCCESS)
        for (uint32_t i = 0; i < n && !found; i++)
            found = !strcmp(e[i].extensionName, name);
    free(e);
    return found;
}

static bool listed(const rlvk_extension_properties *e, uint32_t n, const char *name)
{
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(e[i].extensionName, name))
            return true;
    return false;
}

/**
 * @brief The instance extensions to ask for: portability enumeration when the loader has it, and the window
 * backend's surface extensions when every one of them is there.
 */
static uint32_t instance_exts(rlvk_gipa_fn gipa, const char *out[MAX_INSTANCE_EXTS], bool *surfaces)
{
    uint32_t count = 0, n = 0;
    *surfaces = false;
    rlvk_instance_extensions_fn list = (rlvk_instance_extensions_fn)gipa(0, "vkEnumerateInstanceExtensionProperties");
    rlvk_extension_properties *e = NULL;
    if (list && list(NULL, &n, NULL) == RLVK_SUCCESS && n) {
        e = calloc(n, sizeof *e);
        if (!e || list(NULL, &n, e) < RLVK_SUCCESS)
            n = 0;
    }
    if (listed(e, n, "VK_KHR_portability_enumeration"))
        out[count++] = "VK_KHR_portability_enumeration";
    /* Tools without RenderDoc's in-process API (e.g. Nsight) can request labels explicitly. */
    const char *labels = getenv("RELIFT_VK_LABELS");
    if (listed(e, n, "VK_EXT_debug_utils") && (rl_capture_tool() || (labels && !strcmp(labels, "1")))) {
        out[count++] = "VK_EXT_debug_utils";
        g_debug_utils = true;
    }
    /* the 1.1 query functions on a 1.0 loader: Android's loader calls the driver's
       vkGetPhysicalDeviceImageFormatProperties2 inside vkGetPhysicalDeviceSurfaceFormatsKHR, and fills that entry only
       for a 1.1 instance or one with this extension */
    if (listed(e, n, "VK_KHR_get_physical_device_properties2"))
        out[count++] = "VK_KHR_get_physical_device_properties2";
    const rl_window_backend *b = rl_window_backend_current();
    const char *const *want = b && b->vulkan_extensions && b->vulkan_surface ? b->vulkan_extensions() : NULL;
    if (b && b->vulkan_surface && !(want && want[0]))
        g_no_surface = "the window backend could not load Vulkan or name its surface extensions";
    if (want && want[0]) {
        uint32_t first = count;
        bool all = true;
        for (size_t i = 0; want[i] && all; i++) {
            all = listed(e, n, want[i]) && count < MAX_INSTANCE_EXTS;
            if (all)
                out[count++] = want[i];
            else
                g_no_surface = want[i];
        }
        if (!all)
            count = first;
        *surfaces = all;
        if (all && count < MAX_INSTANCE_EXTS && rl_setting_enum("picture.hdr") &&
            listed(e, n, "VK_EXT_swapchain_colorspace"))
            out[count++] = "VK_EXT_swapchain_colorspace";
    }
    for (uint32_t w = 0; w < g_nwant_inst && count < MAX_INSTANCE_EXTS; w++) {
        bool have = false;
        for (uint32_t i = 0; i < count && !have; i++)
            have = !strcmp(out[i], g_want_inst[w]);
        if (!have && listed(e, n, g_want_inst[w]))
            out[count++] = g_want_inst[w];
    }
#ifdef __ANDROID__
    if (*surfaces && listed(e, n, "VK_KHR_get_surface_capabilities2")) {
        const char *optional[] = { "VK_KHR_get_surface_capabilities2", "VK_KHR_surface_maintenance1",
                                   "VK_EXT_surface_maintenance1" };
        for (unsigned i = 0; i < 3 && count < MAX_INSTANCE_EXTS; ++i) {
            uint32_t j = 0;
            while (j < count && strcmp(out[j], optional[i]))
                ++j;
            if (j == count && listed(e, n, optional[i]))
                out[count++] = optional[i];
        }
    }
#endif
    free(e);
    return count;
}

static bool make_instance(rlvk_dev *d)
{
    rlvk_create_instance_fn create = (rlvk_create_instance_fn)d->gipa(0, "vkCreateInstance");
    if (!create)
        return fail("vkCreateInstance lookup", 0);
    uint32_t api = RLVK_API_VERSION_1_0;
    for (uint32_t i = 0; i < g_nreq; i++)
        api = g_req[i].api > api ? g_req[i].api : api;
    /* At least 1.1 where the loader has it: the device is queried with 1.1 calls (vkGetPhysicalDeviceFeatures2), and
       Android's loader fills its driver table's 1.1 entry points only for a 1.1 instance, while its own swapchain code
       calls them (vkGetPhysicalDeviceSurfaceFormatsKHR on a driver loaded beside the system one called a NULL one). */
    typedef rlvk_result(RLVK_CALL * version_fn)(uint32_t *);
    version_fn version = (version_fn)d->gipa(0, "vkEnumerateInstanceVersion");
    uint32_t have = 0;
    if (version && version(&have) == RLVK_SUCCESS && have >= RLVK_API_VERSION_1_1 && api < RLVK_API_VERSION_1_1)
        api = RLVK_API_VERSION_1_1;
    rlvk_application_info app = {
        .sType = RLVK_ST_APPLICATION_INFO,
        .pApplicationName = "relift",
        .pEngineName = "relift",
        .apiVersion = api,
    };
    d->instance_api = api;
    const char *exts[MAX_INSTANCE_EXTS];
    uint32_t n = instance_exts(d->gipa, exts, &d->surfaces);
    uint32_t core_count = n;
    uint32_t choice = rl_setting_enum("picture.upscaler");
    if ((choice == RL_UPSCALE_XESS || choice == RL_UPSCALE_AUTO) &&
        rl_vendor_load(RL_VENDOR_XESS, g_xe_why, sizeof g_xe_why)) {
        g_xe = rl_xess_requirements();
        g_xe_enabled = rl_xess_instance(&g_xe, api, exts, &n, MAX_INSTANCE_EXTS, g_xe_why, sizeof g_xe_why);
    }
    bool portability = n && !strcmp(exts[0], "VK_KHR_portability_enumeration");
    rlvk_instance_create_info ci = {
        .sType = RLVK_ST_INSTANCE_CREATE_INFO,
        .flags = portability ? RLVK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR : 0,
        .pApplicationInfo = &app,
        .enabledExtensionCount = n,
        .ppEnabledExtensionNames = exts,
    };
#ifdef RL_HAS_METALFX
    rl_metal_export metal_queue = RL_METAL_QUEUE_EXPORT;
    ci.pNext = &metal_queue;
#endif
    rlvk_result r = create(&ci, NULL, &d->instance);
    if (r != RLVK_SUCCESS && g_xe_enabled && n != core_count) {
        snprintf(g_xe_why, sizeof g_xe_why, "vkCreateInstance rejected XeSS extensions (%d)", r);
        g_xe_enabled = false;
        ci.enabledExtensionCount = n = core_count;
        r = create(&ci, NULL, &d->instance);
    }
    if (r == RLVK_ERROR_INCOMPATIBLE_DRIVER)
        return unavailable("no compatible Vulkan driver");
    if (r != RLVK_SUCCESS)
        return fail("vkCreateInstance", r);
    for (uint32_t i = 0; i < n; i++)
        g_inst_exts[i] = exts[i];
    d->instance_exts = g_inst_exts;
    d->ninstance_exts = n;
#define RLVK_LOAD_I(name, ret, args)                                                                                 \
    d->name = (ret(RLVK_CALL *) args)d->gipa(d->instance, #name);                                                    \
    if (!d->name)                                                                                                    \
        return fail(#name " lookup", 0);
    driver_device = (rlvk_gipa_fn)driver_instance(d->instance, "vkGetDeviceProcAddr");
    atomic_store_explicit(&shared_instance, d->instance, memory_order_release);
    RLVK_INSTANCE_FNS(RLVK_LOAD_I)
#undef RLVK_LOAD_I
#define RLVK_LOAD_S(name, ret, args)                                                                                 \
    d->name = (ret(RLVK_CALL *) args)d->gipa(d->instance, #name);                                                    \
    d->surfaces = d->surfaces && d->name;
    if (d->surfaces) {
        RLVK_SURFACE_FNS(RLVK_LOAD_S)
    }
#undef RLVK_LOAD_S
    return true;
}

/** @brief Hands the hardware profile the facts of d's GPU (relift/hwprofile.h). */
static void profile_gpu(rlvk_dev *d)
{
    rlvk_props_fn props = (rlvk_props_fn)d->gipa(d->instance, "vkGetPhysicalDeviceProperties");
    rlvk_device_properties p = { 0 };
    if (props) {
        props(d->phys, &p);
        rl_vkdev_cache_init(d, p.vendorID, p.deviceID, p.driverVersion, p.pipelineCacheUUID);
    }
    rl_hw_gpu_in g = { .device = d->device,
                       .vendor_id = p.vendorID,
                       .device_id = p.deviceID,
                       .driver_version = p.driverVersion,
                       .device_type = p.deviceType,
                       .name = p.deviceName,
                       .heap_count = d->mem.memoryHeapCount > 16 ? 16 : d->mem.memoryHeapCount };
    for (uint32_t i = 0; i < g.heap_count; i++) {
        g.heap_size[i] = d->mem.memoryHeaps[i].size;
        g.heap_flags[i] = (uint32_t)d->mem.memoryHeaps[i].flags;
    }
    uint32_t n = 0;
    rlvk_extension_properties *e = NULL;
    const char **names = NULL;
    if (d->vkEnumerateDeviceExtensionProperties(d->phys, NULL, &n, NULL) == RLVK_SUCCESS && n &&
        (e = calloc(n, sizeof *e)) && (names = calloc(n, sizeof *names)) &&
        d->vkEnumerateDeviceExtensionProperties(d->phys, NULL, &n, e) >= RLVK_SUCCESS) {
        for (uint32_t i = 0; i < n; i++)
            names[i] = e[i].extensionName;
        g.exts = names;
        g.ext_count = n;
    }
    char why[1600];
    g.dlss_installed = p.vendorID == RL_HW_NVIDIA && rl_hw_dlss_installed(why, sizeof why);
    rl_vendor_status(RL_VENDOR_FSR4FG, g_fg_enabled[0] ? d->device : 0, g_fg_why[0]);
    rl_vendor_status(RL_VENDOR_DLSSGFG, g_fg_enabled[1] ? d->device : 0, g_fg_why[1]);
    g.xess_ready = g_xe_enabled;
    rl_vendor_status(RL_VENDOR_XESS, g.xess_ready ? d->device : 0, g_xe_why);
    if (g_f4_enabled) {
        rl_post_device device = { .device = d->device, .physical_device = d->phys };
        memcpy(&device.get_device_proc_addr, &d->vkGetDeviceProcAddr, sizeof device.get_device_proc_addr);
        f4_api api = rl_fsr4_api();
        uint64_t id;
        g.fsr4_provider = rl_fsr4_provider(&device, &api, &id, g_f4_why, sizeof g_f4_why);
    }
    rl_vendor_status(RL_VENDOR_FSR4, g.fsr4_provider ? d->device : 0, g.fsr4_provider ? NULL : g_f4_why);
    rl_hwprofile_device(&g);
    free(names);
    free(e);
}

static void (*on_miss)(const char *name);

void rl_vkdev_on_miss(void (*handler)(const char *name)) { on_miss = handler; }

bool rl_vkdev_allow_fallback(const char *name)
{
    if (!on_miss)
        return true;
    on_miss(name);
    return false;
}

bool rl_vkdev_name_matches(const char *name, const char *want)
{
    for (;;) {
        size_t i = 0;
        while (want[i] && name[i] && tolower((unsigned char)name[i]) == tolower((unsigned char)want[i]))
            i++;
        if (!want[i])
            return true;
        if (!*name++)
            return false;
    }
}

static bool pick_device(rlvk_dev *d)
{
    rlvk_props_fn props = (rlvk_props_fn)d->gipa(d->instance, "vkGetPhysicalDeviceProperties");
    uint32_t n = 0;
    rlvk_result r = d->vkEnumeratePhysicalDevices(d->instance, &n, NULL);
    if (r != RLVK_SUCCESS)
        return fail("vkEnumeratePhysicalDevices", r);
    if (!n)
        return unavailable("no Vulkan physical device");
    rlvk_handle *devs = calloc(n, sizeof *devs);
    if (!devs)
        return fail("allocation", 0);
    r = d->vkEnumeratePhysicalDevices(d->instance, &n, devs);
    if (r != RLVK_SUCCESS) {
        free(devs);
        return fail("vkEnumeratePhysicalDevices", r);
    }
    int best = 12;
    uint32_t need = RLVK_QUEUE_COMPUTE_BIT;
    for (uint32_t i = 0; i < g_nreq; i++)
        need |= g_req[i].queue_flags;
    rl_settings_declare_runtime();
    const char *want = rl_setting_str("vk.device");
    /* A vk.device that matches no host device is a warning, not a core without a device: the second pass takes any,
     * as the forwarding layer's choice does, so the two end on one device and the guest can share the core's. */
    for (int pass = 0; pass < 2 && !d->phys; pass++) {
        if (pass && (!(want && *want) || !rl_vkdev_allow_fallback(want)))
            break;
        if (pass) {
            rl_log(RL_LOG_WARN, "vulkan", "vk.device=%s matches no host device with the queues needed; choosing one",
                   want);
            want = NULL;
        }
        for (uint32_t i = 0; i < n; i++) {
            uint32_t nf = 0;
            d->vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &nf, NULL);
            rlvk_queue_family_properties fam[16];
            nf = nf > 16 ? 16 : nf;
            d->vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &nf, fam);
            rlvk_device_properties p = { 0 };
            if (props)
                props(devs[i], &p);
            if (!pass)
                rl_gpu_caps_add(p.deviceName);
            if (want && *want && !rl_vkdev_name_matches(p.deviceName, want))
                continue;
            for (uint32_t f = 0; f < nf; f++) {
                if ((fam[f].queueFlags & need) != need || !fam[f].queueCount)
                    continue;
                int rank = device_rank(p.deviceType) * 2 + !(fam[f].queueFlags & RLVK_QUEUE_GRAPHICS_BIT);
                if (rank < best) {
                    best = rank;
                    d->phys = devs[i];
                    d->family = f;
                    d->queue_count = fam[f].queueCount;
                    memcpy(d->name, p.deviceName, sizeof d->name);
                    d->type = p.deviceType;
                }
            }
        }
    }
    free(devs);
    if (!d->phys)
        return unavailable("no Vulkan physical device has the required queues");
    d->vkGetPhysicalDeviceMemoryProperties(d->phys, &d->mem);
    return true;
}

/** @brief A VkPhysicalDevicePresentIdFeaturesKHR or VkPhysicalDevicePresentWaitFeaturesKHR. */
typedef struct present_feature {
    int32_t sType;
    struct present_feature *next;
    uint32_t enabled;
} present_feature;

/** @brief A VkPhysicalDeviceFeatures2 with the 55 core feature flags left out of the way. */
typedef struct features2 {
    int32_t sType;
    void *next;
    uint32_t core[55];
} features2;

static present_feature g_present_wait_feat = { 1000248000, NULL, 1 };
static present_feature g_present_id_feat = { 1000294001, &g_present_wait_feat, 1 };

#ifdef __ANDROID__
static bool add_present_fences(rlvk_dev *d, rl_vkdev_build *b)
{
    static present_feature maintenance;
    const char *ext = NULL;
    bool properties = d->instance_api >= RLVK_API_VERSION_1_1;
    for (uint32_t i = 0; i < d->ninstance_exts; ++i) {
        const char *s = d->instance_exts[i];
        if (!strcmp(s, "VK_KHR_get_physical_device_properties2"))
            properties = true;
        if (!strcmp(s, "VK_KHR_surface_maintenance1") && has_device_ext(d, d->phys, "VK_KHR_swapchain_maintenance1"))
            ext = "VK_KHR_swapchain_maintenance1";
        if (!ext && !strcmp(s, "VK_EXT_surface_maintenance1") && has_device_ext(d, d->phys, "VK_EXT_swapchain_maintenance1"))
            ext = "VK_EXT_swapchain_maintenance1";
    }
    if (!d->surfaces || !properties || !ext)
        return false;
    for (const present_feature *l = b->pnext; l; l = l->next)
        if (l->sType == 1000275000)
            return l->enabled && rl_vkdev_add_ext(b, ext);
    typedef void(RLVK_CALL * features2_fn)(rlvk_handle, features2 *);
    features2_fn get = (features2_fn)d->gipa(d->instance, "vkGetPhysicalDeviceFeatures2");
    if (!get)
        get = (features2_fn)d->gipa(d->instance, "vkGetPhysicalDeviceFeatures2KHR");
    if (!get)
        return false;
    maintenance = (present_feature){ 1000275000, NULL, 0 };
    features2 f = { .sType = 1000059000, .next = &maintenance };
    get(d->phys, &f);
    if (!maintenance.enabled || !rl_vkdev_add_ext(b, ext))
        return false;
    rl_vkdev_chain(b, &maintenance);
    return true;
}
#endif

/** @brief Whether the device has both present extensions with their features, and adds them to b when so. */
static bool add_present_wait(rlvk_dev *d, rl_vkdev_build *b)
{
    if (!d->surfaces || !has_device_ext(d, d->phys, "VK_KHR_present_id") ||
        !has_device_ext(d, d->phys, "VK_KHR_present_wait"))
        return false;
    typedef void(RLVK_CALL * features2_fn)(rlvk_handle, features2 *);
    features2_fn get = (features2_fn)d->gipa(d->instance, "vkGetPhysicalDeviceFeatures2");
    if (!get)
        get = (features2_fn)d->gipa(d->instance, "vkGetPhysicalDeviceFeatures2KHR");
    if (!get)
        return false;
    present_feature wait = { 1000248000, NULL, 0 }, id = { 1000294001, &wait, 0 };
    features2 f = { .sType = 1000059000, .next = &id };
    get(d->phys, &f);
    if (!id.enabled || !wait.enabled)
        return false;
    if (!rl_vkdev_add_ext(b, "VK_KHR_present_id") || !rl_vkdev_add_ext(b, "VK_KHR_present_wait"))
        return false;
    bool have_id = false, have_wait = false;
    for (const present_feature *l = b->pnext; l; l = l->next) {
        have_id = have_id || l->sType == g_present_id_feat.sType;
        have_wait = have_wait || l->sType == g_present_wait_feat.sType;
    }
    if (have_id != have_wait)
        return false;
    if (!have_id)
        rl_vkdev_chain(b, &g_present_id_feat);
    return true;
}

static void *merge_features(rlvk_device_create_info *ci, uint32_t *original)
{
    /* VkPhysicalDeviceFeatures2 and pEnabledFeatures are mutually exclusive. A hook can supply the former
     * anywhere in the chain, including behind present-wait or low-latency features added after it. */
    struct header {
        int32_t type;
        const void *next;
    } node;
    for (const void *p = ci->pNext; p && ci->pEnabledFeatures; p = node.next) {
        memcpy(&node, p, sizeof node);
        if (node.type != 1000059000) /* VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 */
            continue;
        uint32_t flags[55]; /* VkPhysicalDeviceFeatures, as in rl_vkdev_build */
        uint8_t *features = (uint8_t *)p + sizeof node;
        memcpy(flags, features, sizeof flags);
        if (original)
            memcpy(original, flags, sizeof flags);
        const uint32_t *want = ci->pEnabledFeatures;
        for (unsigned i = 0; i < 55; i++)
            flags[i] |= want[i];
        memcpy(features, flags, sizeof flags);
        ci->pEnabledFeatures = NULL;
        return features;
    }
    return NULL;
}

void rl_vkdev_merge_features(rlvk_device_create_info *ci) { merge_features(ci, NULL); }

/** @brief A native provider can request a device extension and prepend a persistent feature chain.
 * Standard loaders have no such hook. Neither path establishes 4.x support until the provider query. */
static bool prepare_fsr4(rlvk_dev *d, rl_vkdev_build *b)
{
    uint32_t choice = rl_setting_enum("picture.upscaler");
    if (choice != RL_UPSCALE_FSR4 && choice != RL_UPSCALE_AUTO)
        return false;
    if (!rl_vendor_load(RL_VENDOR_FSR4, g_f4_why, sizeof g_f4_why))
        return false;
    int (*prepare)(uint64_t, uint64_t, rlvk_gipa_fn, const void **, const char **);
    void *sym = rl_vendor_sym(RL_VENDOR_FSR4, "reliftVkPrepareDevice");
    if (!sym)
        return true;
    memcpy(&prepare, &sym, sizeof sym);
    const void *chain = b->pnext;
    const char *ext = NULL;
    int rc = prepare(d->instance, d->phys, d->gipa, &chain, &ext);
    if (rc || (ext && (!has_device_ext(d, d->phys, ext) || !rl_vkdev_add_ext(b, ext)))) {
        snprintf(g_f4_why, sizeof g_f4_why, "Vulkan requirements not met (%d, %s)", rc, ext ? ext : "device features");
        return false;
    }
    b->pnext = chain;
    return true;
}

/** @brief Negotiate the optional frame interpolator independently of the upscaler, for live selection. */
static bool prepare_fg(rlvk_dev *d, rl_vkdev_build *b, uint32_t which)
{
    const rl_vendor_kind kind = which ? RL_VENDOR_DLSSGFG : RL_VENDOR_FSR4FG;
    char *why = g_fg_why[which];
    if (!rl_vendor_load(kind, why, sizeof g_fg_why[which]))
        return false;
    int (*prepare)(uint64_t, uint64_t, rlvk_gipa_fn, const void **, const char **, uint32_t, uint32_t *, uint32_t *);
    void *sym = rl_vendor_sym(kind, "reliftFgPrepareDevice");
    memcpy(&prepare, &sym, sizeof sym);
    const char *exts[16];
    uint32_t n = 0, want[55];
    memcpy(want, b->want, sizeof want);
    rl_vkdev_build next = *b;
    int rc = prepare(d->instance, d->phys, d->gipa, &next.pnext, exts, 16, &n, want);
    if (rc || n > 16) {
        snprintf(why, sizeof g_fg_why[which], "frame generation device requirements not met (%d)", rc);
        return false;
    }
    for (uint32_t i = 0; i < n; i++)
        if (!has_device_ext(d, d->phys, exts[i]) || !rl_vkdev_add_ext(&next, exts[i])) {
            snprintf(why, sizeof g_fg_why[which], "cannot enable %s", exts[i]);
            return false;
        }
    memcpy(b->want, want, sizeof want);
    *b = next;
    return true;
}

rlvk_result rl_vkdev_attempt(rlvk_dev *d, rlvk_device_create_info ci)
{
    uint32_t original[55];
    d->extra.owner = NULL;
    void *merged = merge_features(&ci, original);
    rlvk_result result = d->vkCreateDevice(d->phys, &ci, NULL, &d->device);
    if (result != RLVK_SUCCESS && merged)
        memcpy(merged, original, sizeof original);
    return result;
}

static bool make_device(rlvk_dev *d)
{
    float prio[2] = { 1.0f, 1.0f };
    uint32_t queues = d->queue_count > 1 ? 2 : 1;
    rlvk_device_queue_create_info q = {
        .sType = RLVK_ST_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = d->family,
        .queueCount = queues,
        .pQueuePriorities = prio,
    };
    const char *exts[MAX_DEVICE_EXTS];
    uint32_t n = 0;
    if (has_device_ext(d, d->phys, "VK_KHR_portability_subset"))
        exts[n++] = "VK_KHR_portability_subset";
    d->surfaces = d->surfaces && has_device_ext(d, d->phys, "VK_KHR_swapchain");
    if (d->surfaces)
        exts[n++] = "VK_KHR_swapchain";
    if (d->surfaces && rl_setting_enum("picture.hdr") && has_device_ext(d, d->phys, "VK_EXT_hdr_metadata"))
        exts[n++] = "VK_EXT_hdr_metadata";
    /* Core features: logicOp (index 8 of VkPhysicalDeviceFeatures) when the device has it; hooks add their own. */
    uint32_t have[55] = { 0 }, want[55] = { 0 };
    typedef void(RLVK_CALL * features_fn)(rlvk_handle, void *);
    features_fn getf = (features_fn)d->gipa(d->instance, "vkGetPhysicalDeviceFeatures");
    if (getf) {
        getf(d->phys, have);
        want[8] = have[8];
    }
    d->has_logic_op = want[8] != 0;
    rl_vkdev_build b = { .gipa = d->gipa, .instance = d->instance, .phys = d->phys, .family = d->family,
                         .instance_api = d->instance_api };
    b.exts = exts;
    b.nexts = n;
    b.max_exts = MAX_DEVICE_EXTS;
    b.have = have;
    b.want = want;
    for (uint32_t i = 0; i < g_nreq; i++)
        if (g_req[i].hook && !g_req[i].hook(g_req[i].user, &b))
            return fail(g_req[i].who, 0);
#ifdef __ANDROID__
    d->hardware_buffers = d->surfaces &&
        has_device_ext(d, d->phys, "VK_ANDROID_external_memory_android_hardware_buffer") &&
        has_device_ext(d, d->phys, "VK_EXT_queue_family_foreign") &&
        rl_vkdev_add_ext(&b, "VK_ANDROID_external_memory_android_hardware_buffer") &&
        rl_vkdev_add_ext(&b, "VK_EXT_queue_family_foreign");
    bool timing = d->surfaces && has_device_ext(d, d->phys, "VK_GOOGLE_display_timing") &&
                  rl_vkdev_add_ext(&b, "VK_GOOGLE_display_timing");
#endif
#ifdef RL_HAS_METALFX
    if (has_device_ext(d, d->phys, "VK_EXT_metal_objects"))
        rl_vkdev_add_ext(&b, "VK_EXT_metal_objects");
#endif
    bool present_wait = add_present_wait(d, &b);
#ifdef __ANDROID__
    d->present_fences = add_present_fences(d, &b);
#endif
    rl_gpu_floor_build(d, &b);
    rl_lowlat_build(d, &b);
    const rl_vkdev_build core = b;
    uint32_t core_want[55];
    memcpy(core_want, want, sizeof want);
    g_f4_enabled = prepare_fsr4(d, &b);
    const rl_vkdev_build without_fg = b;
    uint32_t without_fg_want[55];
    memcpy(without_fg_want, want, sizeof want);
    g_fg_enabled[0] = prepare_fg(d, &b, 0);
    g_fg_enabled[1] = prepare_fg(d, &b, 1);
    const rl_vkdev_build without_xess = b;
    uint32_t without_xess_want[55];
    memcpy(without_xess_want, want, sizeof want);
    if (g_xe_enabled)
        g_xe_enabled = rl_xess_device(&g_xe, &b, &g_xe_candidate, g_xe_why, sizeof g_xe_why);
    rlvk_device_create_info ci = {
        .sType = RLVK_ST_DEVICE_CREATE_INFO,
        .pNext = b.pnext,
        .pEnabledFeatures = want,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &q,
        .enabledExtensionCount = b.nexts,
        .ppEnabledExtensionNames = b.exts,
    };
    rlvk_result r = rl_vkdev_attempt(d, ci);
    while (r != RLVK_SUCCESS &&
           (g_xe_enabled || g_fg_enabled[0] || g_fg_enabled[1] || (g_f4_enabled && (b.pnext != core.pnext || b.nexts != core.nexts)))) {
        /* Optional SDK requirements must not stop the game opening a device. Drop the lowest-ranked request first
         * (XeSS, then frame generation), preserving a working FSR 4. */
        if (g_xe_enabled) {
            snprintf(g_xe_why, sizeof g_xe_why, "vkCreateDevice rejected XeSS requirements (%d)", r);
            g_xe_enabled = false;
            rl_xess_discard(&g_xe_candidate);
            b = without_xess;
            memcpy(want, without_xess_want, sizeof want);
        } else if (g_fg_enabled[0] || g_fg_enabled[1]) {
            for (uint32_t k = 0; k < 2; k++)
                if (g_fg_enabled[k])
                    snprintf(g_fg_why[k], sizeof g_fg_why[k], "vkCreateDevice rejected frame generation requirements (%d)", r);
            g_fg_enabled[0] = g_fg_enabled[1] = false;
            b = without_fg;
            memcpy(want, without_fg_want, sizeof want);
        } else {
            snprintf(g_f4_why, sizeof g_f4_why, "vkCreateDevice rejected FSR 4 requirements (%d)", r);
            g_f4_enabled = false;
            b = core;
            memcpy(want, core_want, sizeof want);
        }
        ci.pNext = b.pnext;
        ci.pEnabledFeatures = want;
        ci.enabledExtensionCount = b.nexts;
        ci.ppEnabledExtensionNames = b.exts;
        r = rl_vkdev_attempt(d, ci);
    }
    if (r != RLVK_SUCCESS)
        return fail("vkCreateDevice", r);
    for (uint32_t i = 0; i < b.nexts; i++)
        g_dev_exts[i] = b.exts[i];
    d->device_exts = g_dev_exts;
    d->ndevice_exts = b.nexts;
    d->device_pnext = b.pnext;
#define RLVK_LOAD_D(name, ret, args)                                                                                 \
    d->name = (ret(RLVK_CALL *) args)d->vkGetDeviceProcAddr(d->device, #name);                                       \
    if (!d->name)                                                                                                    \
        return fail(#name " lookup", 0);
    load_checked(d->device);
    if (!driver_QueueSubmit || !driver_WaitForFences || !driver_DeviceWaitIdle || !driver_QueueWaitIdle ||
        !driver_GetFenceStatus)
        return fail("Vulkan completion dispatch lookup", 0);
    d->checked_QueueSubmit = checked_QueueSubmit;
    d->checked_WaitForFences = checked_WaitForFences;
    d->checked_DeviceWaitIdle = checked_DeviceWaitIdle;
    RLVK_DEVICE_FNS(RLVK_LOAD_D)
#undef RLVK_LOAD_D
    if (b.load_extra)
        b.load_extra(d);
#define RLVK_LOAD_W(name, ret, args)                                                                                 \
    d->name = (ret(RLVK_CALL *) args)d->vkGetDeviceProcAddr(d->device, #name);                                       \
    d->surfaces = d->surfaces && d->name;
    if (d->surfaces) {
        RLVK_SWAPCHAIN_FNS(RLVK_LOAD_W)
    }
#undef RLVK_LOAD_W
    d->checked_WaitSemaphores = (rlvk_result(RLVK_CALL *)(rlvk_handle, const void *, uint64_t))d->vkGetDeviceProcAddr(
        d->device, "vkWaitSemaphores");
#ifdef __ANDROID__
    if (timing)
        d->refresh_duration = (rlvk_result(RLVK_CALL *)(rlvk_handle, rlvk_handle, uint64_t *))
            d->vkGetDeviceProcAddr(d->device, "vkGetRefreshCycleDurationGOOGLE");
#endif
    if (present_wait) {
        d->checked_WaitForPresentKHR = (rlvk_result(RLVK_CALL *)(rlvk_handle, rlvk_handle, uint64_t, uint64_t))
            d->vkGetDeviceProcAddr(d->device, "vkWaitForPresentKHR");
        d->present_wait = d->checked_WaitForPresentKHR != NULL;
    }
    d->vkGetDeviceQueue(d->device, d->family, 0, &d->guest_queue);
    d->queue = d->guest_queue;
    if (queues > 1)
        d->vkGetDeviceQueue(d->device, d->family, 1, &d->queue);
    g_shared_queue = d->queue == d->guest_queue;
    atomic_store_explicit(&queues_ready, true, memory_order_release);
    rl_gpu_floor_start(d);
    rl_gpu_hold_start(d);
    rl_lowlat_start(d);
    return true;
}

void rl_vkdev_require(const char *who, uint32_t api_version, uint32_t queue_flags, rl_vkdev_hook *hook, void *user)
{
    pthread_mutex_lock(&g_lock);
    if (g_tried || g_nreq == MAX_REQUIRES) {
        rl_log(RL_LOG_ERROR, "vulkan", "%s asked for Vulkan device requirements %s", who,
               g_tried ? "after the device was made: it came too late, so it must register before the first use of "
                         "the device (guest layers at startup)"
                       : "but too many layers registered");
        pthread_mutex_unlock(&g_lock);
        rl_stop("vulkan", "%s asked for Vulkan device requirements too late or beyond capacity", who);
    }
    g_req[g_nreq++] = (require){ who, api_version, queue_flags, hook, user };
    pthread_mutex_unlock(&g_lock);
}

void rl_vkdev_want_instance_ext(const char *who, const char *name)
{
    pthread_mutex_lock(&g_lock);
    if (g_tried || g_nwant_inst == MAX_WANTED_INSTANCE_EXTS) {
        rl_log(RL_LOG_ERROR, "vulkan", "%s asked for the instance extension %s %s", who, name,
               g_tried ? "after the device was made: it came too late" : "but too many were asked for");
        pthread_mutex_unlock(&g_lock);
        rl_stop("vulkan", "%s asked for the instance extension %s too late or beyond capacity", who, name);
    }
    g_want_inst[g_nwant_inst++] = name;
    pthread_mutex_unlock(&g_lock);
}

bool rl_vkdev_made(void)
{
    pthread_mutex_lock(&g_lock);
    bool t = g_tried;
    pthread_mutex_unlock(&g_lock);
    return t;
}

void rl_vkdev_chain(rl_vkdev_build *b, void *head)
{
    if (!head)
        return;
    struct link {
        int32_t stype;
        struct link *next;
    } *l = head;
    while (l->next)
        l = l->next;
    l->next = (struct link *)(uintptr_t)b->pnext;
    b->pnext = head;
}

bool rl_vkdev_add_ext(rl_vkdev_build *b, const char *name)
{
    for (uint32_t i = 0; i < b->nexts; i++)
        if (!strcmp(b->exts[i], name))
            return true;
    if (b->nexts == b->max_exts)
        return false;
    b->exts[b->nexts++] = name;
    return true;
}

/* Count both queue kinds, including when they alias. A trylock cannot tell
 * our lock from an unrelated thread's legitimate submission. */
#ifndef NDEBUG
static _Thread_local unsigned queues_held;
#define QUEUE_ENTER() (++queues_held)
#define QUEUE_LEAVE() (--queues_held)
#else
#define QUEUE_ENTER() ((void)0)
#define QUEUE_LEAVE() ((void)0)
#endif

void rl_vkdev_guest_queue_lock(void)
{
    rl_gpu_floor_work();
    pthread_mutex_lock(g_shared_queue ? &g_queue : &g_guest_queue);
    QUEUE_ENTER();
}

void rl_vkdev_guest_queue_unlock(void)
{
    QUEUE_LEAVE();
    pthread_mutex_unlock(g_shared_queue ? &g_queue : &g_guest_queue);
}

static _Atomic uint64_t idle_epoch;

uint64_t rl_vkdev_idle_epoch(void) { return atomic_load_explicit(&idle_epoch, memory_order_acquire); }

rlvk_result rl_vkdev_wait_idle(const rlvk_dev *d)
{
    if (!g_shared_queue)
        pthread_mutex_lock(&g_guest_queue);
    rl_vkdev_queue_lock();
    rlvk_result result = rl_vkdev_result(d->checked_DeviceWaitIdle(d->device));
    if (result == RLVK_SUCCESS && d->device == g_dev.device)
        atomic_fetch_add_explicit(&idle_epoch, 1, memory_order_release);
    rl_vkdev_queue_unlock();
    if (!g_shared_queue)
        pthread_mutex_unlock(&g_guest_queue);
    return result;
}

void rl_vkdev_reap(void)
{
    assert(!queues_held);
    pthread_mutex_lock(&g_reaper_lock);
    rlvk_retired *ready = g_reaper;
    if (ready) {
        rlvk_result result = rl_vkdev_wait_idle(&g_dev);
        if (result == RLVK_SUCCESS || rl_vkdev_lost())
            g_reaper = NULL;
        else
            ready = NULL; /* Keep ownership until a future attempt proves completion. */
    }
    pthread_mutex_unlock(&g_reaper_lock);
    while (ready) {
        rlvk_retired *next = ready->next;
        ready->destroy(ready);
        ready = next;
    }
}

void rl_vkdev_retire(rlvk_retired *entry, void (*destroy)(rlvk_retired *))
{
    pthread_mutex_lock(&g_reaper_lock);
    entry->destroy = destroy;
    entry->next = g_reaper;
    g_reaper = entry;
    /* The wrapper keeps its device for the life of the process. Reap again
     * at shutdown in case no later renderer is created or destroyed. */
    if (!g_reaper_registered)
        g_reaper_registered = atexit(rl_vkdev_reap) == 0;
    pthread_mutex_unlock(&g_reaper_lock);
}

const char *rl_vkdev_active_name(void)
{
    return atomic_load_explicit(&g_device_ready, memory_order_acquire) ? g_dev.name : "";
}

const rlvk_dev *rl_vkdev(void)
{
    pthread_mutex_lock(&g_lock);
    if (!g_tried) {
        g_tried = true;
        g_dev.gipa = (rlvk_gipa_fn)rl_hostlib_vulkan_gipa();
        g_ok = g_dev.gipa ? make_instance(&g_dev) && pick_device(&g_dev) && make_device(&g_dev)
                          : unavailable("no Vulkan loader");
        if (g_ok && rl_window_backend_current() == rl_offscreen_backend())
            rl_offscreen_wsi(&g_dev);
        if (g_ok)
            rl_log(RL_LOG_INFO, "vulkan", "core device up on %s, queue family %u, %u queue%s, %s", g_dev.name, g_dev.family,
                   g_shared_queue ? 1u : 2u, g_shared_queue ? "" : "s", g_dev.surfaces ? "with swapchains" : "without swapchains");
        if (g_ok)
            rl_capture_vulkan_up();
        if (g_ok)
            profile_gpu(&g_dev);
        if (g_ok)
            rl_gpu_caps_set_integrated(g_dev.type == 1);
        g_dev.debug_utils = g_ok && g_debug_utils;
        if (g_dev.debug_utils)
            rl_log(RL_LOG_INFO, "vulkan", "a capture tool is loaded: VK_EXT_debug_utils on, for command labels and object names");
        if (g_ok && !g_dev.surfaces && g_no_surface)
            rl_log(RL_LOG_WARN, "vulkan",
                   "NO SWAPCHAINS: the window shows frames copied through host memory, many times slower than a "
                   "swapchain, because the Vulkan instance lacks %s%s",
                   g_no_surface,
                   strstr(g_no_surface, "wayland") ? " (RenderDoc's layer hides it: run under X11 with DISPLAY set)" : "");
        else if (g_ok && !g_dev.surfaces && rl_window_backend_current() && rl_window_backend_current()->vulkan_surface)
            rl_log(RL_LOG_WARN, "vulkan",
                   "NO SWAPCHAINS: the window shows frames copied through host memory, many times slower than a "
                   "swapchain, because the device has no VK_KHR_swapchain");
        atomic_store_explicit(&g_device_ready, g_ok, memory_order_release);
        if (g_ok)
            rl_gpu_caps_set_active(g_dev.name);
    }
    const rlvk_dev *d = g_ok ? &g_dev : NULL;
    pthread_mutex_unlock(&g_lock);
    return d;
}

int rl_vkdev_probe(void)
{
    return rl_vkdev() ? 1 : g_probe_status;
}

void rl_vkdev_queue_lock(void)
{
    pthread_mutex_lock(&g_queue);
    QUEUE_ENTER();
}

void rl_vkdev_queue_unlock(void)
{
    QUEUE_LEAVE();
    pthread_mutex_unlock(&g_queue);
}

int rl_vkdev_memory_type(const rlvk_dev *d, uint32_t bits, uint32_t want, uint32_t nice)
{
    int found = -1;
    for (uint32_t i = 0; i < d->mem.memoryTypeCount; i++) {
        uint32_t f = d->mem.memoryTypes[i].propertyFlags;
        if (!(bits & (1u << i)) || (f & want) != want)
            continue;
        if ((f & nice) == nice)
            return (int)i;
        if (found < 0)
            found = (int)i;
    }
    return found;
}

void rl_vkdev_buf_free(const rlvk_dev *d, rlvk_buf *b)
{
    if (b->map)
        d->vkUnmapMemory(d->device, b->memory);
    if (b->buffer)
        d->vkDestroyBuffer(d->device, b->buffer, NULL);
    if (b->memory)
        d->vkFreeMemory(d->device, b->memory, NULL);
    memset(b, 0, sizeof *b);
}

bool rl_vkdev_buf_make(const rlvk_dev *d, rlvk_buf *b, rlvk_size size, uint32_t usage, bool host, bool cached)
{
    return rl_vkdev_buf_make_reclaim(d, b, size, usage, host, cached, NULL, NULL);
}

bool rl_vkdev_buf_make_reclaim(const rlvk_dev *d, rlvk_buf *b, rlvk_size size, uint32_t usage, bool host,
                               bool cached, bool (*reclaim)(void *), void *context)
{
    rl_vkdev_buf_free(d, b);
    rlvk_buffer_create_info ci = { .sType = RLVK_ST_BUFFER_CREATE_INFO, .size = size, .usage = usage };
    rlvk_result r = d->vkCreateBuffer(d->device, &ci, NULL, &b->buffer);
    if (r != RLVK_SUCCESS)
        return fail("vkCreateBuffer", r);
    rlvk_memory_requirements req;
    d->vkGetBufferMemoryRequirements(d->device, b->buffer, &req);
    uint32_t want = host ? RLVK_MEMORY_PROPERTY_HOST_VISIBLE_BIT : 0;
    uint32_t nice = host ? RLVK_MEMORY_PROPERTY_HOST_COHERENT_BIT | (cached ? RLVK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0)
                         : RLVK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    int type = rl_vkdev_memory_type(d, req.memoryTypeBits, want, nice);
    if (type < 0)
        return fail("finding a memory type", 0);
    rlvk_memory_allocate_info ai = {
        .sType = RLVK_ST_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size,
        .memoryTypeIndex = (uint32_t)type,
    };
    rlvk_handle memory;
    r = d->vkAllocateMemory(d->device, &ai, NULL, &memory);
    if ((r == RLVK_ERROR_OUT_OF_HOST_MEMORY || r == RLVK_ERROR_OUT_OF_DEVICE_MEMORY) &&
        reclaim && !rl_vkdev_lost() && reclaim(context))
        r = d->vkAllocateMemory(d->device, &ai, NULL, &memory);
    if (r != RLVK_SUCCESS)
        return fail("vkAllocateMemory", r);
    b->memory = memory;
    r = d->vkBindBufferMemory(d->device, b->buffer, b->memory, 0);
    if (r != RLVK_SUCCESS)
        return fail("vkBindBufferMemory", r);
    b->size = b->capacity = size;
    b->allocation = req.size;
    b->coherent = (d->mem.memoryTypes[type].propertyFlags & RLVK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    if (host) {
        r = d->vkMapMemory(d->device, b->memory, 0, ~(rlvk_size)0, 0, &b->map);
        if (r != RLVK_SUCCESS)
            return fail("vkMapMemory", r);
    }
    return true;
}

void rl_vkdev_buf_flush(const rlvk_dev *d, const rlvk_buf *b)
{
    rlvk_mapped_memory_range range = { .sType = RLVK_ST_MAPPED_MEMORY_RANGE, .memory = b->memory, .size = ~(rlvk_size)0 };
    if (!b->coherent)
        rl_vkdev_result(d->vkFlushMappedMemoryRanges(d->device, 1, &range));
}

void rl_vkdev_read_end(void) { pthread_rwlock_unlock(&g_readback); }

rlvk_result rl_vkdev_read_begin(const rlvk_dev *d, const rlvk_buf *b)
{
    int err = pthread_rwlock_rdlock(&g_readback);
    if (err) {
        rl_log(RL_LOG_ERROR, "vulkan", "cannot acquire the readback lock (rwlock error %d)", err);
        rl_stop("vulkan", "cannot acquire the readback lock (rwlock error %d)", err);
    }
    if (rl_vkdev_lost()) {
        rl_vkdev_read_end();
        return RLVK_ERROR_DEVICE_LOST;
    }
    if (b && !b->coherent) {
        rlvk_mapped_memory_range range = { .sType = RLVK_ST_MAPPED_MEMORY_RANGE, .memory = b->memory,
                                           .size = ~(rlvk_size)0 };
        rlvk_result r = d->vkInvalidateMappedMemoryRanges(d->device, 1, &range);
        if (r != RLVK_SUCCESS) {
            /* Never upgrade a reader in place, even when invalidate itself reports loss. */
            rl_vkdev_read_end();
            return rl_vkdev_result(r);
        }
    }
    return RLVK_SUCCESS;
}
