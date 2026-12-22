/**
 * @file test_vk.c
 * @brief The Vulkan forwarding layer driven the way lifted guest code drives
 * it: guest structs built in a synthetic guest memory image, arguments in
 * the guest context, thunks reached through vkGetInstanceProcAddr and the
 * dispatch table, run against the host's real Vulkan driver (lavapipe in
 * CI). The layer shows one physical device; RELIFT_VK_DEVICE picks it by a
 * part of its name, and RELIFT_VK_LIST_DEVICES=1 prints the host's device
 * names (one per line) instead of running, for make test to run the tests
 * on each. With no host Vulkan the tests are skipped, unless
 * RELIFT_VK_REQUIRE is set (CI sets it where lavapipe is installed).
 */
#include "arm64.h"
#include "hostlib.h"
#include "runner.h"
#include "services.h"
#include "vi.h"
#include "vkf.h"
#include "vk_overlay_spv.h"
#include "../../../../core/tests/spvfix_mods.h"

#include <relift/appinfo.h>
#include <relift/settings.h>
#include <relift/touchpad.h>
#include <relift/window.h>

#include <dirent.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define THUNKS 0x08000000ull
#define HEAP 0x10000000ull
#define HEAP_SIZE (32ull << 20)
#define STACK 0x20000000ull
#define STACK_SIZE (1ull << 20)
#define MAPWIN 0x40000000ull
#define MAPWIN_SIZE (1ull << 30)
#define CALLBACK_FN 0x09000000ull

static VkResult probe_host_devices(PFN_vkGetInstanceProcAddr gipa, bool list, uint32_t *count)
{
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    PFN_vkEnumerateInstanceExtensionProperties props =
        (PFN_vkEnumerateInstanceExtensionProperties)gipa(NULL, "vkEnumerateInstanceExtensionProperties");
    if (!create || !props)
        return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t n = 0;
    VkResult vr = props(NULL, &n, NULL);
    if (vr != VK_SUCCESS)
        return vr;
    VkExtensionProperties *ext = calloc(n ? n : 1, sizeof *ext);
    if (!ext)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    vr = props(NULL, &n, ext);
    if (vr != VK_SUCCESS) {
        free(ext);
        return vr;
    }
    const char *portability = "VK_KHR_portability_enumeration";
    bool have = false;
    for (uint32_t i = 0; i < n; i++)
        have |= !strcmp(ext[i].extensionName, portability);
    free(ext);
    VkInstanceCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .flags = have ? 1u : 0u,
        .enabledExtensionCount = have ? 1u : 0u,
        .ppEnabledExtensionNames = &portability,
    };
    VkInstance inst = NULL;
    vr = create(&ci, NULL, &inst);
    if (vr == VK_ERROR_INCOMPATIBLE_DRIVER)
        return VK_SUCCESS;
    if (vr != VK_SUCCESS)
        return vr;
    PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance");
    PFN_vkEnumeratePhysicalDevices enumerate = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties properties =
        (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
    if (!destroy)
        return VK_ERROR_INITIALIZATION_FAILED;
    vr = enumerate ? enumerate(inst, count, NULL) : VK_ERROR_INITIALIZATION_FAILED;
    if (vr == VK_SUCCESS && list && *count) {
        VkPhysicalDevice *pd = calloc(*count, sizeof *pd);
        vr = !pd ? VK_ERROR_OUT_OF_HOST_MEMORY : !properties ? VK_ERROR_INITIALIZATION_FAILED
                                                           : enumerate(inst, count, pd);
        if (vr == VK_SUCCESS)
            for (uint32_t i = 0; i < *count; i++) {
                VkPhysicalDeviceProperties prop;
                properties(pd[i], &prop);
                printf("%s\n", prop.deviceName);
            }
        free(pd);
    }
    destroy(inst, NULL);
    return vr;
}

__attribute__((constructor(200))) static void probe_vulkan(void)
{
    bool list = getenv("RELIFT_VK_LIST_DEVICES") != NULL;
    void *raw = rl_hostlib_vulkan_gipa();
    if (!raw) {
        if (list)
            _exit(0);
        t_skip_suite("no host Vulkan loader");
        return;
    }
    PFN_vkGetInstanceProcAddr gipa;
    memcpy(&gipa, &raw, sizeof gipa);
    uint32_t count = 0;
    VkResult vr = probe_host_devices(gipa, list, &count);
    if (list) {
        fflush(stdout);
        _exit(vr == VK_SUCCESS ? 0 : 1);
    }
    if (vr != VK_SUCCESS) {
        t_fail_suite("host Vulkan device enumeration");
    } else if (!count) {
        t_skip_suite("no usable host Vulkan ICD or physical device");
    } else {
        t_device_probed_suite();
    }
}

static const rl_guest_desc vk_guest = {
    .name = "vk-test",
    .page_size = 0x1000,
    .address_bits = 36,
    .tick_hz = 19200000,
};

static rl_vm g_vm;
static rl_ctx *g_c;
static uint8_t *g_mem;
static uint64_t g_brk;
static uint64_t g_inst;

#define GP(a) ((void *)(uintptr_t)(a))

static uint64_t galloc(uint64_t n)
{
    g_brk = (g_brk + 15) & ~15ull;
    uint64_t a = g_brk;
    g_brk += n;
    memset(g_mem + a, 0, n);
    return a;
}

static uint64_t gput(const void *p, uint64_t n)
{
    uint64_t a = galloc(n);
    memcpy(g_mem + a, p, n);
    return a;
}

static uint64_t gstr(const char *s) { return gput(s, strlen(s) + 1); }

static uint64_t gstrv(const char *const *s, unsigned n)
{
    uint64_t v[8];
    for (unsigned i = 0; i < n; i++)
        v[i] = gstr(s[i]);
    return gput(v, 8 * n);
}

static uint64_t g64(uint64_t a) { return rl_ld64(g_mem, a); }

static uint32_t g32(uint64_t a) { return rl_ld32(g_mem, a); }

/** @brief The return address a lifted call site passes in x30: a thunk that returns normally returns it. */
#define CALLER_RET 0x0000000071e7c000ull

static uint64_t g_rc;

/** @brief Calls the guest address fn with args the way a BLR from lifted code does; returns x0. */
static uint64_t gcall_addr(uint64_t fn, const uint64_t *args, unsigned n)
{
    uint64_t sp = STACK + STACK_SIZE - 4096;
    for (unsigned i = 0; i < n; i++) {
        if (i < 8)
            g_c->x[i] = args[i];
        else
            rl_st64(g_mem, sp + 8 * (i - 8), args[i]);
    }
    g_c->sp = sp;
    g_c->x[19] = 0x1919191919191919ull;
    g_c->x[30] = CALLER_RET;
    g_rc = rl_indirect(g_c, fn)(g_c, g_mem);
    return g_c->x[0];
}

static uint64_t gipa(uint64_t inst, const char *name)
{
    uint64_t a[2] = { inst, gstr(name) };
    uint64_t sp = STACK + STACK_SIZE - 4096;
    g_c->x[0] = a[0];
    g_c->x[1] = a[1];
    g_c->sp = sp;
    g_c->x[30] = CALLER_RET;
    rl_fn f = rl_vk_import("vkGetInstanceProcAddr");
    g_rc = f(g_c, g_mem);
    return g_c->x[0];
}

static uint64_t gcall(const char *name, const uint64_t *args, unsigned n)
{
    uint64_t fn = gipa(g_inst, name);
    if (!fn) {
        t_note("no guest address for %s\n", name);
        return (uint32_t)VK_ERROR_FEATURE_NOT_PRESENT;
    }
    return gcall_addr(fn, args, n);
}

#define G(name, ...)                                                                                                   \
    ({                                                                                                                 \
        uint64_t g_args_[] = { __VA_ARGS__ };                                                                          \
        gcall(name, g_args_, sizeof g_args_ / sizeof g_args_[0]);                                                      \
    })

#define VKR(x) ((int32_t)(uint32_t)(x))

static int boot_with(const rl_vk_surface_provider *surfaces, void *gipa)
{
    if (rl_core_init(&vk_guest, rl_arm64_cpu()) != 0)
        return -1;
    if (rl_vm_init(&g_vm, 36, 0) != 0)
        return -1;
    rl_set_mem_base(g_vm.base);
    rl_fault_install(&g_vm);
    g_mem = g_vm.base;
    if (rl_vm_set(&g_vm, HEAP, HEAP_SIZE, RL_VM_RW, 1, RL_VM_FRESH) || rl_vm_set(&g_vm, STACK, STACK_SIZE, RL_VM_RW, 2, RL_VM_FRESH))
        return -1;
    g_brk = HEAP;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return -1;
    rl_thread_bind(t);
    g_c = t->ctx;
    rl_vk_config cfg = {
        .thunk_base = THUNKS,
        .vm = &g_vm,
        .map_base = MAPWIN,
        .map_size = MAPWIN_SIZE,
        .map_tag = 3,
        .surfaces = surfaces,
        .gipa = gipa,
    };
    if (rl_vk_init(&cfg) != 0) {
        t_note("no host Vulkan: install a Vulkan loader and driver (mesa lavapipe works headless)\n");
        return -1;
    }
    const rl_unit *u = rl_vk_unit();
    if (rl_units_register(&u, 1) != 0)
        return -1;
    rl_dispatch_view(g_c);
    return 0;
}

static int boot(const rl_vk_surface_provider *surfaces) { return boot_with(surfaces, NULL); }

static uint64_t make_instance(const char *const *exts, unsigned n_exts, uint64_t pnext)
{
    VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = GP(gstr("relift-vk-test")),
        .applicationVersion = 1,
        .pEngineName = GP(gstr("synthetic guest")),
        .apiVersion = VKF_API_VERSION(1, 1),
    };
    VkInstanceCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pNext = GP(pnext),
        .pApplicationInfo = GP(gput(&app, sizeof app)),
        .enabledExtensionCount = n_exts,
        .ppEnabledExtensionNames = n_exts ? GP(gstrv(exts, n_exts)) : NULL,
    };
    uint64_t out = galloc(8);
    g_inst = 0;
    int32_t r = VKR(G("vkCreateInstance", gput(&ci, sizeof ci), 0, out));
    if (r != VK_SUCCESS) {
        t_note("vkCreateInstance: %d\n", r);
        return 0;
    }
    g_inst = g64(out);
    return g_inst;
}

static uint32_t physical_devices(uint64_t *out, uint32_t cap)
{
    uint64_t gn = galloc(4);
    if (!T_CHECK_SETUP(VKR(G("vkEnumeratePhysicalDevices", g_inst, gn, 0)) == VK_SUCCESS))
        return 0;
    uint32_t n = g32(gn);
    if (n > cap)
        n = cap;
    rl_st32(g_mem, gn, n);
    uint64_t arr = galloc(8ull * n);
    int32_t r = VKR(G("vkEnumeratePhysicalDevices", g_inst, gn, arr));
    if (!T_CHECK_SETUP(r == VK_SUCCESS || r == VK_INCOMPLETE))
        return 0;
    n = g32(gn);
    for (uint32_t i = 0; i < n; i++)
        out[i] = g64(arr + 8 * i);
    return n;
}

static void device_name(uint64_t pd, char *name)
{
    uint64_t gp = galloc(sizeof(VkPhysicalDeviceProperties));
    G("vkGetPhysicalDeviceProperties", pd, gp);
    memcpy(name, g_mem + gp + offsetof(VkPhysicalDeviceProperties, deviceName), 256);
}

static uint32_t queue_family(uint64_t pd, uint32_t flags)
{
    uint64_t gn = galloc(4);
    G("vkGetPhysicalDeviceQueueFamilyProperties", pd, gn, 0);
    uint32_t n = g32(gn);
    uint64_t arr = galloc(n * sizeof(VkQueueFamilyProperties));
    G("vkGetPhysicalDeviceQueueFamilyProperties", pd, gn, arr);
    for (uint32_t i = 0; i < g32(gn); i++)
        if ((g32(arr + i * sizeof(VkQueueFamilyProperties)) & flags) == flags)
            return i;
    return UINT32_MAX;
}

static uint64_t make_device(uint64_t pd, uint32_t qf, const char *const *exts, unsigned n_exts)
{
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = qf,
        .queueCount = 1,
        .pQueuePriorities = GP(gput(&prio, 4)),
    };
    VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = GP(gput(&qci, sizeof qci)),
        .enabledExtensionCount = n_exts,
        .ppEnabledExtensionNames = n_exts ? GP(gstrv(exts, n_exts)) : NULL,
    };
    uint64_t out = galloc(8);
    int32_t r = VKR(G("vkCreateDevice", pd, gput(&dci, sizeof dci), 0, out));
    if (r != VK_SUCCESS) {
        t_note("vkCreateDevice: %d\n", r);
        return 0;
    }
    return g64(out);
}

static uint32_t memory_type(uint64_t pd, uint32_t bits, uint32_t want)
{
    uint64_t gm = galloc(sizeof(VkPhysicalDeviceMemoryProperties));
    G("vkGetPhysicalDeviceMemoryProperties", pd, gm);
    VkPhysicalDeviceMemoryProperties mp;
    memcpy(&mp, g_mem + gm, sizeof mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want)
            return i;
    return UINT32_MAX;
}

TEST(vk_thunk_table)
{
    CHECK_EQ(boot(NULL), 0);
    uint64_t ci = rl_vk_guest_addr("vkCreateInstance");
    CHECK(ci >= THUNKS && ci < THUNKS + rl_vk_thunk_bytes());
    CHECK(rl_vk_import("vkGetInstanceProcAddr") != NULL);
    CHECK(rl_vk_import("vkNotACommand") == NULL);
    CHECK_EQ(gipa(0, "vkCreateInstance"), ci);
    CHECK_EQ(g_rc, CALLER_RET);
    CHECK_EQ(gipa(0, "vkCmdDraw"), 0);
    CHECK_EQ(gipa(0, "vkNotACommand"), 0);
    CHECK_EQ(rl_vk_guest_addr("vkGetPhysicalDeviceProperties2KHR"), rl_vk_guest_addr("vkGetPhysicalDeviceProperties2"));
    CHECK_EQ(rl_vk_guest_addr("vkMapMemory2KHR"), 0);
    CHECK(rl_dispatch_find(ci) != NULL);
}

TEST(vk_thunks_return_to_the_callers_link_register)
{
    CHECK_EQ(boot(NULL), 0);
    gipa(0, "vkCreateInstance");
    CHECK_EQ(g_rc, CALLER_RET);
    uint64_t gn = galloc(4);
    G("vkEnumerateInstanceExtensionProperties", 0, gn, 0);
    CHECK_EQ(g_rc, CALLER_RET);
    G("vkEnumerateInstanceVersion", gn);
    CHECK_EQ(g_rc, CALLER_RET);
    uint64_t bad[4] = { 0x5600000000000bad, 0, 0, 0 };
    gcall_addr(rl_vk_guest_addr("vkCmdDraw"), bad, 4);
    CHECK_EQ(g_rc, CALLER_RET);
    gcall_addr(rl_vk_guest_addr("vkDestroyDevice"), bad, 2);
    CHECK_EQ(g_rc, CALLER_RET);
}

static int g_cap_gate, g_cap_done;

static bool cap_gate_wait(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&g_cap_gate, __ATOMIC_ACQUIRE)) {
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, NULL);
    }
    return true;
}

static void cap_mark_done(void *arg)
{
    (void)arg;
    __atomic_store_n(&g_cap_done, 1, __ATOMIC_RELEASE);
}

static int cap_files(const char *dir, char *path, size_t n)
{
    DIR *dp = opendir(dir);
    int count = 0;
    struct dirent *e;
    while (dp && (e = readdir(dp)))
        if (!strncmp(e->d_name, "frame-", 6)) {
            snprintf(path, n, "%s/%s", dir, e->d_name);
            count++;
        }
    if (dp)
        closedir(dp);
    return count;
}

TEST(vk_capture_is_written_off_the_presenting_thread)
{
    char dir[512], path[1024] = { 0 };
    const char *tmp = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/relift-vk-capture-async-%d", tmp && *tmp ? tmp : "/tmp", (int)getpid());
    rl_vk_capture(dir);
    static const uint8_t px[2 * 2 * 4] = { 255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255 };
    g_cap_gate = g_cap_done = 0;
    vkf_capture_job job = { .frame = 7, .guest_ns = 1000000, .w = 2, .h = 2, .stride = 8, .px = px,
                            .ready = cap_gate_wait, .done = cap_mark_done };
    vkf_capture_queue(&job);
    CHECK_EQ(cap_files(dir, path, sizeof path), 0);
    CHECK_EQ(__atomic_load_n(&g_cap_done, __ATOMIC_ACQUIRE), 0);
    __atomic_store_n(&g_cap_gate, 1, __ATOMIC_RELEASE);
    vkf_capture_flush();
    CHECK_EQ(__atomic_load_n(&g_cap_done, __ATOMIC_ACQUIRE), 1);
    CHECK_EQ(cap_files(dir, path, sizeof path), 1);
    CHECK(strstr(path, "frame-000007-00000001ms.png") != NULL);
    FILE *f = fopen(path, "rb");
    uint8_t head[8] = { 0 };
    CHECK(f && fread(head, 1, 8, f) == 8);
    if (f)
        fclose(f);
    CHECK(!memcmp(head, "\x89PNG\r\n\x1a\n", 8));
    remove(path);
    rmdir(dir);
    rl_vk_capture(NULL);
}

TEST(vk_stop_capture_names_each_image_without_a_present_time)
{
    char dir[512], first[600], second[600], present[600];
    const char *tmp = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/relift-vk-capture-stop-%d", tmp && *tmp ? tmp : "/tmp", (int)getpid());
    rl_vk_capture(dir);
    static const uint8_t px[] = { 255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255 };
    CHECK(vkf_capture_write_stop(5, 3, 2, 2, px, 8));
    CHECK(vkf_capture_write_stop(5, 4, 2, 2, px, 8));
    snprintf(first, sizeof first, "%s/stop-000005-image03-2x2.png", dir);
    snprintf(second, sizeof second, "%s/stop-000005-image04-2x2.png", dir);
    snprintf(present, sizeof present, "%s/frame-000005-00000000ms.png", dir);
    const char *paths[] = { first, second };
    for (size_t i = 0; i < sizeof paths / sizeof paths[0]; i++) {
        FILE *f = fopen(paths[i], "rb");
        uint8_t head[8] = { 0 };
        CHECK(f && fread(head, 1, sizeof head, f) == sizeof head);
        if (f)
            fclose(f);
        CHECK(!memcmp(head, "\x89PNG\r\n\x1a\n", sizeof head));
        remove(paths[i]);
    }
    CHECK(access(present, F_OK) != 0);
    rmdir(dir);
    rl_vk_capture(NULL);
}

/**
 * @brief How many of n presents vkf_capture_due takes (first and last), with the scene first drawing before present
 * scene_at (n: never); UINT32_MAX when a present's number is not its index.
 */
static uint32_t cap_window_take(uint64_t n, uint64_t scene_at, uint64_t *first, uint64_t *last)
{
    uint32_t taken = 0;
    *first = *last = UINT64_MAX;
    for (uint64_t i = 0; i < n; i++) {
        if (i == scene_at)
            vkf_capture_scene();
        uint64_t f;
        if (vkf_capture_due(&f)) {
            if (f != i)
                return UINT32_MAX;
            *first = taken++ ? *first : f;
            *last = f;
        }
    }
    return taken;
}

TEST(vk_capture_window_counts_from_the_first_present_after_the_scene_drew)
{
    char dir[512];
    const char *tmp = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/relift-vk-capture-scene-%d", tmp && *tmp ? tmp : "/tmp", (int)getpid());
    setenv("RELIFT_VK_CAPTURE_WINDOW", "100-110", 1);
    uint64_t first, last;
    /* Without a layer that reports the scene, the window counts from boot, as before. */
    rl_vk_capture(dir);
    CHECK_EQ(cap_window_take(400, 50, &first, &last), 10u);
    CHECK_EQ(first, 100u);
    CHECK_EQ(last, 109u);
    /* A layer that reports it: the same window counts from the scene, however long the load before it ran. */
    for (uint64_t scene = 0; scene <= 230; scene += 115) {
        rl_vk_capture(dir);
        vkf_capture_scene_layer();
        CHECK_EQ(cap_window_take(400, scene, &first, &last), 10u);
        CHECK_EQ(first, scene + 100);
        CHECK_EQ(last, scene + 109);
    }
    /* Only the first scene counts; a scene that never draws takes nothing. */
    rl_vk_capture(dir);
    vkf_capture_scene_layer();
    vkf_capture_scene();
    CHECK_EQ(cap_window_take(400, 30, &first, &last), 10u);
    CHECK_EQ(first, 100u);
    rl_vk_capture(dir);
    vkf_capture_scene_layer();
    CHECK_EQ(cap_window_take(400, 400, &first, &last), 0u);
    unsetenv("RELIFT_VK_CAPTURE_WINDOW");
    rl_vk_capture(NULL);
    rmdir(dir);
}

TEST(vk_instance_and_physical_devices)
{
    CHECK_EQ(boot(NULL), 0);
    uint64_t gn = galloc(4);
    CHECK_EQ(VKR(G("vkEnumerateInstanceExtensionProperties", 0, gn, 0)), VK_SUCCESS);
    CHECK(g32(gn) <= vkg_instance_ext_count);
    uint64_t inst = make_instance(NULL, 0, 0);
    CHECK(inst != 0);
    CHECK_EQ(inst >> 56, 0x56);
    CHECK(vkf_obj_of(inst, VKG_KIND_VkInstance) != NULL);
    CHECK((uint64_t)(uintptr_t)vkf_obj_of(inst, VKG_KIND_VkInstance)->host != inst);
    CHECK(gipa(inst, "vkCmdDraw") != 0);
    CHECK_EQ(gipa(inst, "vkCreateViSurfaceNN"), 0);
    uint64_t pds[8];
    uint32_t n = physical_devices(pds, 8);
    CHECK(n > 0);
    uint64_t again[8];
    CHECK_EQ(physical_devices(again, 8), n);
    CHECK_EQ(again[0], pds[0]);
    for (uint32_t i = 0; i < n; i++) {
        char name[256];
        device_name(pds[i], name);
        CHECK(name[0] != 0);
        VkPhysicalDeviceVulkan12Properties v12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES };
        uint64_t g12 = gput(&v12, sizeof v12);
        VkPhysicalDeviceDriverProperties drv = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES, .pNext = GP(g12) };
        uint64_t gdrv = gput(&drv, sizeof drv);
        VkPhysicalDeviceIDProperties idp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES, .pNext = GP(gdrv) };
        uint64_t gid = gput(&idp, sizeof idp);
        VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = GP(gid) };
        uint64_t gp2 = gput(&p2, sizeof p2);
        G("vkGetPhysicalDeviceProperties2KHR", pds[i], gp2);
        CHECK_EQ(g64(gp2 + 8), gid);
        CHECK_EQ(g64(gid + 8), gdrv);
        CHECK_EQ(g64(gdrv + 8), g12);
        CHECK(!strcmp((const char *)g_mem + gp2 + 16 + offsetof(VkPhysicalDeviceProperties, deviceName), name));
        CHECK_EQ(g32(gdrv + offsetof(VkPhysicalDeviceDriverProperties, driverID)), VK_DRIVER_ID_NVIDIA_PROPRIETARY);
        CHECK(!strcmp((const char *)g_mem + gdrv + offsetof(VkPhysicalDeviceDriverProperties, driverName), "NVIDIA"));
        CHECK_EQ(g32(g12 + offsetof(VkPhysicalDeviceVulkan12Properties, driverID)), 0);
        uint8_t zero[VK_UUID_SIZE] = { 0 };
        CHECK(memcmp(g_mem + gid + offsetof(VkPhysicalDeviceIDProperties, deviceUUID), zero, VK_UUID_SIZE) != 0);
        t_note("  device %u: %s\n", i, name);
        uint64_t en = galloc(4);
        CHECK_EQ(VKR(G("vkEnumerateDeviceExtensionProperties", pds[i], 0, en, 0)), VK_SUCCESS);
        CHECK(g32(en) <= vkg_device_ext_count);
    }
    G("vkDestroyInstance", inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
}

/** @brief Records an image-layout barrier through vkCmdPipelineBarrier (ten arguments: two go on the guest stack). */
static void barrier(uint64_t cb, uint64_t image, VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst)
{
    VkImageMemoryBarrier b = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = src,
        .dstAccessMask = dst,
        .oldLayout = from,
        .newLayout = to,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = (VkImage)GP(image),
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    G("vkCmdPipelineBarrier", cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, 0, 0, 0, 1,
      gput(&b, sizeof b));
}

#define W 64
#define H 64

typedef struct mapped_buf {
    uint64_t buf;
    uint64_t mem;
    uint64_t ptr;
} mapped_buf;

static int make_mapped(uint64_t pd, uint64_t dev, uint64_t size, uint32_t usage, mapped_buf *out)
{
    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    uint64_t gb = galloc(8);
    if (VKR(G("vkCreateBuffer", dev, gput(&bci, sizeof bci), 0, gb)) != VK_SUCCESS)
        return -1;
    out->buf = g64(gb);
    uint64_t greq = galloc(sizeof(VkMemoryRequirements));
    G("vkGetBufferMemoryRequirements", dev, out->buf, greq);
    VkMemoryRequirements req;
    memcpy(&req, g_mem + greq, sizeof req);
    uint32_t t = memory_type(pd, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (t == UINT32_MAX)
        return -1;
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = t };
    uint64_t gm = galloc(8);
    if (VKR(G("vkAllocateMemory", dev, gput(&mai, sizeof mai), 0, gm)) != VK_SUCCESS)
        return -1;
    out->mem = g64(gm);
    if (VKR(G("vkBindBufferMemory", dev, out->buf, out->mem, 0)) != VK_SUCCESS)
        return -1;
    uint64_t gptr = galloc(8);
    if (VKR(G("vkMapMemory", dev, out->mem, 0, VK_WHOLE_SIZE, 0, gptr)) != VK_SUCCESS)
        return -1;
    out->ptr = g64(gptr);
    return 0;
}

/** @brief Clears an image on the GPU, copies it and a guest-written buffer into a mapped buffer, and checks both through guest memory. */
static void clear_and_read_back(int expect_mode, bool mix_adapters)
{
    CHECK_EQ(boot(NULL), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pds[8];
    uint32_t n = physical_devices(pds, 8);
    CHECK(n > 0);
    unsigned ran = 0;
    for (uint32_t i = 0; i < n + mix_adapters; i++) {
        bool incompatible = mix_adapters && i == 0;
        uint64_t pd = pds[i - (mix_adapters && i > 0)];
        char name[256];
        device_name(pd, name);
        uint32_t qf = queue_family(pd, VK_QUEUE_GRAPHICS_BIT);
        CHECK(qf != UINT32_MAX);
        uint64_t dev = make_device(pd, qf, NULL, 0);
        CHECK(dev != 0);
        int mode = incompatible ? RL_VK_MAP_IMPORT : rl_vk_device_map_mode(dev);
        t_note("  %s: maps by %s\n", name, mode == RL_VK_MAP_PLACED ? "placed" : mode == RL_VK_MAP_IMPORT ? "import" : "shadow");
        if (expect_mode != RL_VK_MAP_AUTO && mode != expect_mode) {
            G("vkDestroyDevice", dev, 0);
            continue;
        }
        uint64_t gq = galloc(8);
        G("vkGetDeviceQueue", dev, qf, 0, gq);
        uint64_t queue = g64(gq);
        CHECK(vkf_obj_of(queue, VKG_KIND_VkQueue) != NULL);
        G("vkGetDeviceQueue", dev, qf, 0, gq);
        CHECK_EQ(g64(gq), queue);

        mapped_buf rb, up;
        CHECK_EQ(make_mapped(pd, dev, 2 * W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb), 0);
        CHECK_EQ(make_mapped(pd, dev, W * H * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &up), 0);
        CHECK(rb.ptr >= MAPWIN && rb.ptr + 2 * W * H * 4 <= MAPWIN + MAPWIN_SIZE);
        CHECK(up.ptr >= MAPWIN && up.ptr + W * H * 4 <= MAPWIN + MAPWIN_SIZE);
        memset(g_mem + rb.ptr, 0xEE, 2 * W * H * 4);
        for (uint32_t p = 0; p < W * H; p++)
            rl_st32(g_mem, up.ptr + 4 * p, 0xA5000000u | p);

        VkImageCreateInfo ici = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = VK_FORMAT_R8G8B8A8_UNORM,
            .extent = { W, H, 1 },
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        };
        uint64_t gi = galloc(8);
        CHECK_EQ(VKR(G("vkCreateImage", dev, gput(&ici, sizeof ici), 0, gi)), VK_SUCCESS);
        uint64_t image = g64(gi);
        VkMemoryRequirements2 mr2 = { .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
        uint64_t gmr = gput(&mr2, sizeof mr2);
        VkImageMemoryRequirementsInfo2 iri = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, .image = (VkImage)GP(image) };
        G("vkGetImageMemoryRequirements2", dev, gput(&iri, sizeof iri), gmr);
        VkMemoryRequirements req;
        memcpy(&req, g_mem + gmr + offsetof(VkMemoryRequirements2, memoryRequirements), sizeof req);
        CHECK(req.size >= W * H * 4);
        uint32_t t = memory_type(pd, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (t == UINT32_MAX)
            t = memory_type(pd, req.memoryTypeBits, 0);
        VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = t };
        uint64_t gim = galloc(8);
        CHECK_EQ(VKR(G("vkAllocateMemory", dev, gput(&mai, sizeof mai), 0, gim)), VK_SUCCESS);
        CHECK_EQ(VKR(G("vkBindImageMemory", dev, image, g64(gim), 0)), VK_SUCCESS);

        VkCommandPoolCreateInfo pci = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
            .queueFamilyIndex = qf,
        };
        uint64_t gpool = galloc(8);
        CHECK_EQ(VKR(G("vkCreateCommandPool", dev, gput(&pci, sizeof pci), 0, gpool)), VK_SUCCESS);
        uint64_t pool = g64(gpool);
        VkCommandBufferAllocateInfo cai = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = (VkCommandPool)GP(pool),
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        uint64_t gcb = galloc(8);
        CHECK_EQ(VKR(G("vkAllocateCommandBuffers", dev, gput(&cai, sizeof cai), gcb)), VK_SUCCESS);
        uint64_t cb = g64(gcb);
        CHECK(vkf_obj_of(cb, VKG_KIND_VkCommandBuffer) != NULL);

        VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        CHECK_EQ(VKR(G("vkBeginCommandBuffer", cb, gput(&bi, sizeof bi))), VK_SUCCESS);
        barrier(cb, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
        VkClearColorValue color = { .float32 = { 0.25f, 0.5f, 0.75f, 1.0f } };
        VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        G("vkCmdClearColorImage", cb, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, gput(&color, sizeof color), 1, gput(&range, sizeof range));
        barrier(cb, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_ACCESS_TRANSFER_READ_BIT);
        VkBufferImageCopy bic = {
            .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .imageExtent = { W, H, 1 },
        };
        G("vkCmdCopyImageToBuffer", cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.buf, 1, gput(&bic, sizeof bic));
        VkBufferCopy bc = { .srcOffset = 0, .dstOffset = W * H * 4, .size = W * H * 4 };
        G("vkCmdCopyBuffer", cb, up.buf, rb.buf, 1, gput(&bc, sizeof bc));
        VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
        G("vkCmdPipelineBarrier", cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, gput(&mb, sizeof mb), 0, 0, 0, 0);
        CHECK_EQ(VKR(G("vkEndCommandBuffer", cb)), VK_SUCCESS);

        VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        uint64_t gf = galloc(8);
        CHECK_EQ(VKR(G("vkCreateFence", dev, gput(&fci, sizeof fci), 0, gf)), VK_SUCCESS);
        uint64_t fence = g64(gf);
        VkSubmitInfo si = {
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .commandBufferCount = 1,
            .pCommandBuffers = GP(gput(&cb, 8)),
        };
        CHECK_EQ(VKR(G("vkQueueSubmit", queue, 1, gput(&si, sizeof si), fence)), VK_SUCCESS);
        CHECK_EQ(VKR(G("vkWaitForFences", dev, 1, gput(&fence, 8), VK_TRUE, 10000000000ull)), VK_SUCCESS);

        unsigned bad = 0;
        for (uint32_t p = 0; p < W * H; p++) {
            uint32_t v = rl_ld32(g_mem, rb.ptr + 4 * p);
            uint8_t r = v & 0xFF, gch = (v >> 8) & 0xFF, b = (v >> 16) & 0xFF, a = v >> 24;
            if (r < 63 || r > 65 || gch < 127 || gch > 129 || b < 190 || b > 192 || a != 255)
                bad++;
            if (rl_ld32(g_mem, rb.ptr + W * H * 4 + 4 * p) != (0xA5000000u | p))
                bad++;
        }
        t_note("  %s: first pixel 0x%08x, copied word 0x%08x, %u bad\n", name, rl_ld32(g_mem, rb.ptr),
                rl_ld32(g_mem, rb.ptr + W * H * 4 + 4), bad);
        CHECK_EQ(bad, 0);

        G("vkUnmapMemory", dev, rb.mem);
        uint64_t gptr = galloc(8);
        CHECK_EQ(VKR(G("vkMapMemory", dev, rb.mem, 16, VK_WHOLE_SIZE, 0, gptr)), VK_SUCCESS);
        CHECK_EQ(rl_ld32(g_mem, g64(gptr) + W * H * 4 - 16 + 4), 0xA5000001u);

        G("vkDestroyFence", dev, fence, 0);
        G("vkFreeCommandBuffers", dev, pool, 1, gcb);
        CHECK(vkf_obj_of(cb, VKG_KIND_VkCommandBuffer) == NULL);
        G("vkDestroyCommandPool", dev, pool, 0);
        G("vkDestroyImage", dev, image, 0);
        G("vkFreeMemory", dev, g64(gim), 0);
        G("vkDestroyBuffer", dev, rb.buf, 0);
        G("vkFreeMemory", dev, rb.mem, 0);
        G("vkDestroyBuffer", dev, up.buf, 0);
        G("vkFreeMemory", dev, up.mem, 0);
        G("vkDestroyDevice", dev, 0);
        CHECK(vkf_obj_of(dev, VKG_KIND_VkDevice) == NULL);
        CHECK(vkf_obj_of(queue, VKG_KIND_VkQueue) == NULL);
        ran++;
    }
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
    if (expect_mode == RL_VK_MAP_AUTO)
        CHECK(ran != 0);
    else
        (void)T_NEED_FEATURE("forced Vulkan memory mapping mode", ran != 0);
}

TEST(vk_clear_and_read_back)
{
    clear_and_read_back(RL_VK_MAP_AUTO, false);
}

TEST(vk_clear_and_read_back_placed)
{
    CHECK_EQ(setenv(RL_VK_MAP_ENV, "placed", 1), 0);
    clear_and_read_back(RL_VK_MAP_PLACED, false);
}

TEST(vk_clear_and_read_back_import)
{
    CHECK_EQ(setenv(RL_VK_MAP_ENV, "import", 1), 0);
    clear_and_read_back(RL_VK_MAP_IMPORT, false);
}

TEST(vk_clear_and_read_back_shadow)
{
    CHECK_EQ(setenv(RL_VK_MAP_ENV, "shadow", 1), 0);
    clear_and_read_back(RL_VK_MAP_SHADOW, false);
}

TEST(vk_mixed_adapters_do_not_skip_if_one_ran)
{
    CHECK_EQ(setenv(RL_VK_MAP_ENV, "shadow", 1), 0);
    clear_and_read_back(RL_VK_MAP_SHADOW, true);
    CHECK(!t_stopped());
}

TEST(vk_mapped_memory_is_guest_memory)
{
    CHECK_EQ(setenv(RL_VK_MAP_ENV, "shadow", 1), 0);
    CHECK_EQ(boot(NULL), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pds[8];
    CHECK(physical_devices(pds, 8) > 0);
    uint32_t qf = queue_family(pds[0], VK_QUEUE_TRANSFER_BIT);
    if (qf == UINT32_MAX)
        qf = queue_family(pds[0], VK_QUEUE_GRAPHICS_BIT);
    uint64_t dev = make_device(pds[0], qf, NULL, 0);
    CHECK(dev != 0);
    mapped_buf b;
    CHECK_EQ(make_mapped(pds[0], dev, 4096, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &b), 0);
    t_probe p = t_write(b.ptr, 7);
    CHECK(!p.faulted);
    G("vkUnmapMemory", dev, b.mem);
    p = t_write(b.ptr, 7);
    CHECK(p.faulted);
    CHECK_EQ(p.addr, b.ptr);
    G("vkDestroyBuffer", dev, b.buf, 0);
    G("vkFreeMemory", dev, b.mem, 0);
    G("vkDestroyDevice", dev, 0);
    G("vkDestroyInstance", g_inst, 0);
}

/** @brief In import mode a dedicated buffer allocation is still backed by guest pages: the host sees guest writes with no sync. */
TEST(vk_import_backs_dedicated_buffer_memory)
{
    CHECK_EQ(setenv(RL_VK_MAP_ENV, "import", 1), 0);
    CHECK_EQ(boot(NULL), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pds[8];
    CHECK(physical_devices(pds, 8) > 0);
    uint32_t qf = queue_family(pds[0], VK_QUEUE_GRAPHICS_BIT);
    uint64_t dev = make_device(pds[0], qf, NULL, 0);
    CHECK(dev != 0);
    if (!T_NEED_FEATURE("host pointer import", rl_vk_device_map_mode(dev) == RL_VK_MAP_IMPORT)) {
        G("vkDestroyDevice", dev, 0);
        G("vkDestroyInstance", g_inst, 0);
        return;
    }
    enum { SIZE = 1 << 16 };
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = SIZE, .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT };
    uint64_t gb = galloc(8);
    CHECK_EQ(VKR(G("vkCreateBuffer", dev, gput(&bci, sizeof bci), 0, gb)), VK_SUCCESS);
    uint64_t buf = g64(gb);
    uint64_t greq = galloc(sizeof(VkMemoryRequirements));
    G("vkGetBufferMemoryRequirements", dev, buf, greq);
    VkMemoryRequirements req;
    memcpy(&req, g_mem + greq, sizeof req);
    uint32_t t = memory_type(pds[0], req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(t != UINT32_MAX);
    VkMemoryDedicatedAllocateInfo ded = { .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .buffer = (VkBuffer)(uintptr_t)buf };
    uint64_t gded = gput(&ded, sizeof ded);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = GP(gded), .allocationSize = req.size, .memoryTypeIndex = t };
    uint64_t gm = galloc(8);
    CHECK_EQ(VKR(G("vkAllocateMemory", dev, gput(&mai, sizeof mai), 0, gm)), VK_SUCCESS);
    uint64_t mem = g64(gm);
    CHECK_EQ(VKR(G("vkBindBufferMemory", dev, buf, mem, 0)), VK_SUCCESS);
    uint64_t gptr = galloc(8);
    CHECK_EQ(VKR(G("vkMapMemory", dev, mem, 0, VK_WHOLE_SIZE, 0, gptr)), VK_SUCCESS);
    uint64_t ptr = g64(gptr);
    memset(g_mem + ptr, 0x5a, SIZE);

    vkf_obj *o = vkf_obj_of(dev, VKG_KIND_VkDevice);
    CHECK(o != NULL);
    void *host = NULL;
    CHECK_EQ(VKF_FN(o->fns, vkMapMemory)(o->host, (VkDeviceMemory)(uintptr_t)mem, 0, VK_WHOLE_SIZE, 0, &host), VK_SUCCESS);
    CHECK(host == g_mem + ptr);
    CHECK_EQ(((uint8_t *)host)[SIZE - 1], 0x5a);
    VKF_FN(o->fns, vkUnmapMemory)(o->host, (VkDeviceMemory)(uintptr_t)mem);

    G("vkUnmapMemory", dev, mem);
    G("vkDestroyBuffer", dev, buf, 0);
    G("vkFreeMemory", dev, mem, 0);
    G("vkDestroyDevice", dev, 0);
    G("vkDestroyInstance", g_inst, 0);
}

/**
 * @brief A shadow allocation keeps the guest's writes made while a submit is in
 * flight: the device fills one half, the guest rewrites the other half between
 * the submit and the fence check, and both survive the wait and a second submit.
 */
TEST(vk_shadow_keeps_guest_writes_across_waits)
{
    CHECK_EQ(setenv(RL_VK_MAP_ENV, "shadow", 1), 0);
    CHECK_EQ(boot(NULL), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pds[8];
    CHECK(physical_devices(pds, 8) > 0);
    uint64_t pd = pds[0];
    uint32_t qf = queue_family(pd, VK_QUEUE_GRAPHICS_BIT);
    CHECK(qf != UINT32_MAX);
    uint64_t dev = make_device(pd, qf, NULL, 0);
    CHECK(dev != 0);
    CHECK_EQ(rl_vk_device_map_mode(dev), RL_VK_MAP_SHADOW);
    uint64_t gq = galloc(8);
    G("vkGetDeviceQueue", dev, qf, 0, gq);
    uint64_t queue = g64(gq);

    enum { HALF = 4096 };
    mapped_buf b;
    CHECK_EQ(make_mapped(pd, dev, 2 * HALF, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &b), 0);
    memset(g_mem + b.ptr, 0x11, 2 * HALF);

    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qf };
    uint64_t gpool = galloc(8);
    CHECK_EQ(VKR(G("vkCreateCommandPool", dev, gput(&pci, sizeof pci), 0, gpool)), VK_SUCCESS);
    VkCommandBufferAllocateInfo cai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = (VkCommandPool)GP(g64(gpool)),
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 2,
    };
    uint64_t gcb = galloc(16);
    CHECK_EQ(VKR(G("vkAllocateCommandBuffers", dev, gput(&cai, sizeof cai), gcb)), VK_SUCCESS);
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    for (unsigned i = 0; i < 2; i++) {
        uint64_t cb = g64(gcb + 8 * i);
        CHECK_EQ(VKR(G("vkBeginCommandBuffer", cb, gput(&bi, sizeof bi))), VK_SUCCESS);
        if (i == 0)
            G("vkCmdFillBuffer", cb, b.buf, 0, HALF, 0x22222222u);
        G("vkCmdPipelineBarrier", cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, gput(&mb, sizeof mb), 0, 0, 0, 0);
        CHECK_EQ(VKR(G("vkEndCommandBuffer", cb)), VK_SUCCESS);
    }
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    uint64_t gf = galloc(8);
    CHECK_EQ(VKR(G("vkCreateFence", dev, gput(&fci, sizeof fci), 0, gf)), VK_SUCCESS);
    uint64_t fence = g64(gf);
    uint64_t gfence = gput(&fence, 8);

    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = GP(gcb) };
    CHECK_EQ(VKR(G("vkQueueSubmit", queue, 1, gput(&si, sizeof si), fence)), VK_SUCCESS);
    memset(g_mem + b.ptr + HALF, 0x33, HALF);
    G("vkGetFenceStatus", dev, fence);
    CHECK_EQ(VKR(G("vkWaitForFences", dev, 1, gfence, VK_TRUE, UINT64_MAX)), VK_SUCCESS);
    memset(g_mem + b.ptr + HALF, 0x44, 16);
    CHECK_EQ(VKR(G("vkResetFences", dev, 1, gfence)), VK_SUCCESS);
    si.pCommandBuffers = GP(gcb + 8);
    CHECK_EQ(VKR(G("vkQueueSubmit", queue, 1, gput(&si, sizeof si), fence)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkWaitForFences", dev, 1, gfence, VK_TRUE, UINT64_MAX)), VK_SUCCESS);

    unsigned device_bad = 0, guest_bad = 0;
    for (uint32_t i = 0; i < HALF; i++) {
        if (g_mem[b.ptr + i] != 0x22)
            device_bad++;
        if (g_mem[b.ptr + HALF + i] != (i < 16 ? 0x44 : 0x33))
            guest_bad++;
    }
    t_note("  shadow: %u device bytes and %u guest bytes wrong\n", device_bad, guest_bad);
    CHECK_EQ(device_bad, 0);
    CHECK_EQ(guest_bad, 0);

    G("vkDestroyFence", dev, fence, 0);
    G("vkDestroyCommandPool", dev, g64(gpool), 0);
    G("vkDestroyBuffer", dev, b.buf, 0);
    G("vkFreeMemory", dev, b.mem, 0);
    G("vkDestroyDevice", dev, 0);
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
}

/**
 * @brief A tracked shadow allocation opens only the chunks the guest touches:
 * a write to one chunk opens it, a submit closes it and moves the write to the
 * device, and a read after the wait opens only the chunk it reads, which then
 * holds the device's bytes.
 */
TEST(vk_shadow_tracks_only_touched_chunks)
{
    CHECK_EQ(setenv(RL_VK_MAP_ENV, "shadow", 1), 0);
    CHECK_EQ(boot(NULL), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pds[8];
    CHECK(physical_devices(pds, 8) > 0);
    uint64_t pd = pds[0];
    uint32_t qf = queue_family(pd, VK_QUEUE_GRAPHICS_BIT);
    CHECK(qf != UINT32_MAX);
    uint64_t dev = make_device(pd, qf, NULL, 0);
    CHECK(dev != 0);
    uint64_t gq = galloc(8);
    G("vkGetDeviceQueue", dev, qf, 0, gq);
    uint64_t queue = g64(gq);

    enum { CHUNK = 64 * 1024, CHUNKS = 8 };
    mapped_buf b;
    CHECK_EQ(make_mapped(pd, dev, CHUNKS * CHUNK, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, &b), 0);
    uint64_t opened = rl_vk_shadow_chunks_opened();
    memset(g_mem + b.ptr + 5 * CHUNK, 0x55, 256);
    CHECK_EQ(rl_vk_shadow_chunks_opened(), opened + 1);

    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qf };
    uint64_t gpool = galloc(8);
    CHECK_EQ(VKR(G("vkCreateCommandPool", dev, gput(&pci, sizeof pci), 0, gpool)), VK_SUCCESS);
    VkCommandBufferAllocateInfo cai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = (VkCommandPool)GP(g64(gpool)),
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    uint64_t gcb = galloc(8);
    CHECK_EQ(VKR(G("vkAllocateCommandBuffers", dev, gput(&cai, sizeof cai), gcb)), VK_SUCCESS);
    uint64_t cb = g64(gcb);
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK_EQ(VKR(G("vkBeginCommandBuffer", cb, gput(&bi, sizeof bi))), VK_SUCCESS);
    VkBufferCopy copy = { .srcOffset = 5 * CHUNK, .dstOffset = 2 * CHUNK, .size = 256 };
    G("vkCmdCopyBuffer", cb, b.buf, b.buf, 1, gput(&copy, sizeof copy));
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    G("vkCmdPipelineBarrier", cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, gput(&mb, sizeof mb), 0, 0, 0, 0);
    CHECK_EQ(VKR(G("vkEndCommandBuffer", cb)), VK_SUCCESS);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = GP(gcb) };
    CHECK_EQ(VKR(G("vkQueueSubmit", queue, 1, gput(&si, sizeof si), 0)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkQueueWaitIdle", queue)), VK_SUCCESS);

    unsigned bad = 0;
    for (uint32_t i = 0; i < 256; i++)
        if (g_mem[b.ptr + 2 * CHUNK + i] != 0x55)
            bad++;
    CHECK_EQ(bad, 0);
    CHECK_EQ(rl_vk_shadow_chunks_opened(), opened + 2);
    CHECK_EQ(g_mem[b.ptr + 7 * CHUNK], 0);
    CHECK_EQ(rl_vk_shadow_chunks_opened(), opened + 3);

    G("vkDestroyCommandPool", dev, g64(gpool), 0);
    G("vkDestroyBuffer", dev, b.buf, 0);
    G("vkFreeMemory", dev, b.mem, 0);
    G("vkDestroyDevice", dev, 0);
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
}

/** @brief Unmapping a shadow mapping hands the guest's unflushed writes to the device: a fresh mapping reads them back. */
TEST(vk_shadow_unmap_flushes_guest_writes)
{
    CHECK_EQ(setenv(RL_VK_MAP_ENV, "shadow", 1), 0);
    CHECK_EQ(boot(NULL), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pds[8];
    CHECK(physical_devices(pds, 8) > 0);
    uint64_t pd = pds[0];
    uint32_t qf = queue_family(pd, VK_QUEUE_GRAPHICS_BIT);
    CHECK(qf != UINT32_MAX);
    uint64_t dev = make_device(pd, qf, NULL, 0);
    CHECK(dev != 0);

    mapped_buf b;
    CHECK_EQ(make_mapped(pd, dev, 4096, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &b), 0);
    memset(g_mem + b.ptr, 0x66, 4096);
    G("vkUnmapMemory", dev, b.mem);
    uint64_t gptr = galloc(8);
    CHECK_EQ(VKR(G("vkMapMemory", dev, b.mem, 0, VK_WHOLE_SIZE, 0, gptr)), VK_SUCCESS);
    uint64_t again = g64(gptr);
    unsigned bad = 0;
    for (uint32_t i = 0; i < 4096; i++)
        if (g_mem[again + i] != 0x66)
            bad++;
    CHECK_EQ(bad, 0);

    G("vkDestroyBuffer", dev, b.buf, 0);
    G("vkFreeMemory", dev, b.mem, 0);
    G("vkDestroyDevice", dev, 0);
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
}

static uint64_t g_cb_calls, g_cb_user, g_cb_sev, g_cb_x19, g_cb_len, g_cb_sp;
static char g_cb_msg[256];

static uint64_t guest_messenger(rl_ctx *restrict c, uint8_t *mem)
{
    g_cb_calls++;
    g_cb_sev = c->x[0];
    g_cb_user = c->x[3];
    g_cb_x19 = c->x[19];
    uint64_t data = c->x[2];
    uint64_t msg = rl_ld64(mem, data + offsetof(VkDebugUtilsMessengerCallbackDataEXT, pMessage));
    snprintf(g_cb_msg, sizeof g_cb_msg, "%s", (const char *)mem + msg);
    g_cb_len = strlen((const char *)mem + msg);
    g_cb_sp = c->sp;
    c->x[19] = 0xDEAD;
    c->x[0] = VK_FALSE;
    return RL_OK;
}

static const rl_fn_entry cb_entries[] = { { CALLBACK_FN, 4, 0, guest_messenger } };
static const rl_unit cb_unit = {
    .abi_version = RL_ABI_VERSION,
    .ctx_size = sizeof(rl_ctx),
    .fn_count = 1,
    .fns = cb_entries,
    .name = "test-callbacks",
    .flags = RL_UNIT_HOST,
};

TEST(vk_debug_messenger_calls_guest_code)
{
    CHECK_EQ(boot(NULL), 0);
    const rl_unit *u = &cb_unit;
    CHECK_EQ(rl_units_register(&u, 1), 0);
    rl_dispatch_view(g_c);
    const char *exts[] = { "VK_EXT_debug_utils" };
    CHECK(make_instance(exts, 1, 0) != 0);
    VkDebugUtilsMessengerCreateInfoEXT mci = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT,
        .pfnUserCallback = (PFN_vkDebugUtilsMessengerCallbackEXT)GP(CALLBACK_FN),
        .pUserData = GP(0x1234567),
    };
    uint64_t gm = galloc(8);
    CHECK_EQ(VKR(G("vkCreateDebugUtilsMessengerEXT", g_inst, gput(&mci, sizeof mci), 0, gm)), VK_SUCCESS);
    VkDebugUtilsMessengerCallbackDataEXT d = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT,
        .pMessageIdName = GP(gstr("relift")),
        .pMessage = GP(gstr("hello from the synthetic guest")),
    };
    uint64_t before = g_cb_calls;
    G("vkSubmitDebugUtilsMessageEXT", g_inst, VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT, VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT,
      gput(&d, sizeof d));
    CHECK_EQ(g_rc, CALLER_RET);
    CHECK_EQ(g_cb_calls, before + 1);
    CHECK_EQ(g_cb_sev, VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT);
    CHECK_EQ(g_cb_user, 0x1234567);
    CHECK(!strcmp(g_cb_msg, "hello from the synthetic guest"));
    CHECK_EQ(g_cb_x19, 0x1919191919191919ull);
    CHECK_EQ(g_c->x[19], 0x1919191919191919ull);
    G("vkDestroyDebugUtilsMessengerEXT", g_inst, g64(gm), 0);
    G("vkSubmitDebugUtilsMessageEXT", g_inst, VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT, VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT,
      gput(&d, sizeof d));
    CHECK_EQ(g_cb_calls, before + 1);
    G("vkDestroyInstance", g_inst, 0);
}

TEST(vk_debug_message_longer_than_the_guest_stack_reaches_the_guest_cut_short)
{
    CHECK_EQ(boot(NULL), 0);
    const rl_unit *u = &cb_unit;
    CHECK_EQ(rl_units_register(&u, 1), 0);
    rl_dispatch_view(g_c);
    const char *exts[] = { "VK_EXT_debug_utils" };
    CHECK(make_instance(exts, 1, 0) != 0);
    VkDebugUtilsMessengerCreateInfoEXT mci = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT,
        .pfnUserCallback = (PFN_vkDebugUtilsMessengerCallbackEXT)GP(CALLBACK_FN),
    };
    uint64_t gm = galloc(8);
    CHECK_EQ(VKR(G("vkCreateDebugUtilsMessengerEXT", g_inst, gput(&mci, sizeof mci), 0, gm)), VK_SUCCESS);
    uint64_t n = 2 * STACK_SIZE;
    uint64_t text = galloc(n + 1);
    for (uint64_t i = 0; i < n; i++)
        g_mem[text + i] = (uint8_t)('a' + i % 26);
    VkDebugUtilsMessengerCallbackDataEXT d = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT,
        .pMessageIdName = GP(gstr("relift")),
        .pMessage = GP(text),
    };
    uint64_t before = g_cb_calls;
    G("vkSubmitDebugUtilsMessageEXT", g_inst, VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT, VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT,
      gput(&d, sizeof d));
    CHECK_EQ(g_rc, CALLER_RET);
    CHECK_EQ(g_cb_calls, before + 1);
    t_note("  message of %llu bytes reached the guest as %llu, guest sp %#llx\n", (unsigned long long)n,
            (unsigned long long)g_cb_len, (unsigned long long)g_cb_sp);
    CHECK(g_cb_len > 0 && g_cb_len < STACK_SIZE / 2);
    CHECK(!strncmp(g_cb_msg, "abcdefghijklmnopqrstuvwxyzabcdef", 32));
    CHECK(g_cb_sp >= STACK + (64u << 10));
    G("vkDestroyDebugUtilsMessengerEXT", g_inst, g64(gm), 0);
    G("vkDestroyInstance", g_inst, 0);
}

static uint32_t g_host_w = 64, g_host_h = 64;
static uint64_t g_host_gen;

static const char *const g_headless_exts[] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME, NULL };

static int32_t headless_surface(void *host_instance, void *gipa, uint64_t *surface)
{
    PFN_vkGetInstanceProcAddr get;
    memcpy(&get, &gipa, sizeof get);
    PFN_vkVoidFunction raw = get(host_instance, "vkCreateHeadlessSurfaceEXT");
    PFN_vkCreateHeadlessSurfaceEXT f;
    memcpy(&f, &raw, sizeof f);
    if (!f)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkHeadlessSurfaceCreateInfoEXT ci = { .sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT };
    VkSurfaceKHR s = NULL;
    VkResult r = f(host_instance, &ci, NULL, &s);
    *surface = (uint64_t)(uintptr_t)s;
    return r;
}

static int32_t headless_create(void *user, void *host_instance, void *gipa, uint64_t guest_window, uint64_t *surface)
{
    (void)user;
    (void)guest_window;
    return headless_surface(host_instance, gipa, surface);
}

static void resizable_extent(void *user, uint64_t surface, uint32_t guest[2], uint32_t host[2], uint64_t *generation)
{
    (void)user;
    (void)surface;
    guest[0] = 64;
    guest[1] = 64;
    host[0] = g_host_w;
    host[1] = g_host_h;
    *generation = g_host_gen;
}

static rl_vk_surface_provider g_resizable = { .extent = resizable_extent };

static int64_t mono_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec;
}

/** @brief Whether the one PNG in dir is 64x64 with every pixel the clear color (0, 0.5, 1); removes it and dir. */
/** @brief True when the PNG at path (removed after) is 64 x 64 of the clear color the tests draw. */
static bool png_is_the_clear_color(const char *path, int format)
{
    FILE *f = fopen(path, "rb");
    static uint8_t png[64 * 1024];
    size_t n = f ? fread(png, 1, sizeof png, f) : 0;
    if (f)
        fclose(f);
    remove(path);
    bool srgb = format == VK_FORMAT_B8G8R8A8_SRGB || format == VK_FORMAT_R8G8B8A8_SRGB;
    uint8_t g = srgb ? 188 : 128;
    if (n < 8 + 25 + 8 + 2 + 5 || memcmp(png, "\x89PNG\r\n\x1a\n", 8) || memcmp(png + 12, "IHDR", 4))
        return false;
    uint32_t w = (uint32_t)png[16] << 24 | (uint32_t)png[17] << 16 | (uint32_t)png[18] << 8 | png[19];
    uint32_t h = (uint32_t)png[20] << 24 | (uint32_t)png[21] << 16 | (uint32_t)png[22] << 8 | png[23];
    if (w != 64 || h != 64 || memcmp(png + 37, "IDAT", 4))
        return false;
    const uint8_t *raw = png + 41 + 2 + 5;
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *row = raw + y * (1 + w * 3);
        if (row[0] != 0)
            return false;
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t *p = row + 1 + x * 3;
            if (p[0] > 1 || p[1] < g - 1 || p[1] > g + 1 || p[2] < 254)
                return false;
        }
    }
    return true;
}

static bool capture_is_the_clear_color(const char *dir, int format)
{
    DIR *dp = opendir(dir);
    if (!dp)
        return false;
    char path[1024] = { 0 };
    struct dirent *e;
    while ((e = readdir(dp)))
        if (!strncmp(e->d_name, "frame-000000-", 13))
            snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
    closedir(dp);
    bool ok = path[0] && png_is_the_clear_color(path, format);
    rmdir(dir);
    return ok;
}

TEST(vk_present_shows_the_surface_sized_corner_of_a_larger_image)
{
    uint32_t c[2];
    vkf_present_crop(1920, 1080, 1280, 720, c);
    CHECK(c[0] == 1280 && c[1] == 720);
    vkf_present_crop(1920, 1080, 1920, 1080, c);
    CHECK(c[0] == 1920 && c[1] == 1080);
    /* a surface larger than the image, or no size: the whole image */
    vkf_present_crop(1280, 720, 1920, 1080, c);
    CHECK(c[0] == 1280 && c[1] == 720);
    vkf_present_crop(1280, 720, 0, 0, c);
    CHECK(c[0] == 1280 && c[1] == 720);
}

static int32_t create_instance_with_layer(const char *layer)
{
    const char *layers[] = { layer };
    VkInstanceCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .enabledLayerCount = 1,
        .ppEnabledLayerNames = GP(gstrv(layers, 1)),
    };
    uint64_t out = galloc(8);
    int32_t r = VKR(G("vkCreateInstance", gput(&ci, sizeof ci), 0, out));
    g_inst = r == VK_SUCCESS ? g64(out) : 0;
    return r;
}

TEST(vk_the_consoles_swapchain_layer_is_the_only_layer)
{
    CHECK_EQ(boot(NULL), 0);
    uint64_t gn = galloc(4);
    CHECK_EQ(VKR(G("vkEnumerateInstanceLayerProperties", gn, 0)), VK_SUCCESS);
    CHECK_EQ(g32(gn), 1);
    uint64_t lp = galloc(sizeof(VkLayerProperties));
    CHECK_EQ(VKR(G("vkEnumerateInstanceLayerProperties", gn, lp)), VK_SUCCESS);
    const VkLayerProperties *l = (const VkLayerProperties *)(g_mem + lp);
    CHECK(!strcmp(l->layerName, "VK_LAYER_NN_vi_swapchain"));
    CHECK_EQ(l->specVersion, (1u << 22) | (2u << 12) | 204u);
    CHECK_EQ(l->implementationVersion, 1);
    CHECK(!strcmp(l->description, "Nintendo VI Swapchain Layer"));

    uint64_t nn = gstr("VK_LAYER_NN_vi_swapchain"), other = gstr("VK_LAYER_KHRONOS_validation");
    CHECK_EQ(VKR(G("vkEnumerateInstanceExtensionProperties", nn, gn, 0)), VK_SUCCESS);
    CHECK_EQ(g32(gn), 1);
    uint64_t ep = galloc(sizeof(VkExtensionProperties));
    CHECK_EQ(VKR(G("vkEnumerateInstanceExtensionProperties", nn, gn, ep)), VK_SUCCESS);
    CHECK(!strcmp((const char *)g_mem + ep, "VK_KHR_surface"));
    CHECK_EQ(g32(ep + offsetof(VkExtensionProperties, specVersion)), 25);
    CHECK_EQ(VKR(G("vkEnumerateInstanceExtensionProperties", other, gn, 0)), VK_ERROR_LAYER_NOT_PRESENT);

    CHECK_EQ(create_instance_with_layer("VK_LAYER_KHRONOS_validation"), VK_ERROR_LAYER_NOT_PRESENT);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pds[8];
    CHECK(physical_devices(pds, 8) > 0);
    CHECK_EQ(VKR(G("vkEnumerateDeviceLayerProperties", pds[0], gn, 0)), VK_SUCCESS);
    CHECK_EQ(g32(gn), 0);

    CHECK_EQ(create_instance_with_layer("VK_LAYER_NN_vi_swapchain"), VK_SUCCESS);
    CHECK(physical_devices(pds, 8) > 0);
    CHECK_EQ(VKR(G("vkEnumerateDeviceLayerProperties", pds[0], gn, 0)), VK_SUCCESS);
    CHECK_EQ(g32(gn), 1);
    rl_st32(g_mem, gn, 7);
    CHECK_EQ(VKR(G("vkEnumerateDeviceExtensionProperties", pds[0], nn, gn, 0)), VK_SUCCESS);
    CHECK_EQ(g32(gn), 0);
    CHECK_EQ(VKR(G("vkEnumerateDeviceExtensionProperties", pds[0], other, gn, 0)), VK_ERROR_LAYER_NOT_PRESENT);
}

TEST(vk_vi_surface_presents_headless)
{
    g_resizable.instance_extensions = rl_vk_headless_surfaces()->instance_extensions;
    g_resizable.offscreen = true;
    g_host_w = g_host_h = 64;
    g_host_gen = 0;
    CHECK_EQ(boot(&g_resizable), 0);
    uint64_t gn = galloc(4);
    CHECK_EQ(VKR(G("vkEnumerateInstanceExtensionProperties", 0, gn, 0)), VK_SUCCESS);
    uint32_t n = g32(gn);
    uint64_t props = galloc(n * sizeof(VkExtensionProperties));
    CHECK_EQ(VKR(G("vkEnumerateInstanceExtensionProperties", 0, gn, props)), VK_SUCCESS);
    bool vi = false;
    for (uint32_t i = 0; i < n; i++)
        vi = vi || !strcmp((const char *)g_mem + props + i * sizeof(VkExtensionProperties), "VK_NN_vi_surface");
    CHECK(vi);
    const char *exts[] = { "VK_KHR_surface", "VK_NN_vi_surface" };
    CHECK(make_instance(exts, 2, 0) != 0);
    CHECK(gipa(g_inst, "vkCreateViSurfaceNN") != 0);
    VkViSurfaceCreateInfoNN sci = { .sType = VK_STRUCTURE_TYPE_VI_SURFACE_CREATE_INFO_NN, .window = GP(galloc(64)) };
    uint64_t gs = galloc(8);
    CHECK_EQ(VKR(G("vkCreateViSurfaceNN", g_inst, gput(&sci, sizeof sci), 0, gs)), VK_SUCCESS);
    uint64_t surface = g64(gs);
    CHECK(surface != 0);
    uint64_t pds[8];
    uint32_t np = physical_devices(pds, 8);
    unsigned presented = 0;
    for (uint32_t i = 0; i < np && !presented; i++) {
        char name[256];
        device_name(pds[i], name);
        uint32_t qf = queue_family(pds[i], VK_QUEUE_GRAPHICS_BIT);
        uint64_t gsup = galloc(4);
        if (qf == UINT32_MAX || VKR(G("vkGetPhysicalDeviceSurfaceSupportKHR", pds[i], qf, surface, gsup)) != VK_SUCCESS || !g32(gsup))
            continue;
        uint64_t gcaps = galloc(sizeof(VkSurfaceCapabilitiesKHR));
        CHECK_EQ(VKR(G("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", pds[i], surface, gcaps)), VK_SUCCESS);
        VkSurfaceCapabilitiesKHR caps;
        memcpy(&caps, g_mem + gcaps, sizeof caps);
        CHECK_EQ(caps.minImageCount, 2);
        CHECK_EQ(caps.maxImageCount, 3);
        CHECK_EQ(caps.minImageExtent.width, 1);
        CHECK_EQ(caps.maxImageExtent.width, 4096);
        CHECK_EQ(caps.maxImageExtent.height, 4096);
        CHECK_EQ(caps.maxImageArrayLayers, 1);
        CHECK_EQ(caps.supportedTransforms, VK_SURFACE_TRANSFORM_INHERIT_BIT_KHR);
        CHECK_EQ(caps.currentTransform, VK_SURFACE_TRANSFORM_INHERIT_BIT_KHR);
        CHECK_EQ(caps.supportedCompositeAlpha, VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR);
        CHECK_EQ(caps.supportedUsageFlags, 0x9fu);
        uint64_t gfn = galloc(4);
        CHECK_EQ(VKR(G("vkGetPhysicalDeviceSurfaceFormatsKHR", pds[i], surface, gfn, 0)), VK_SUCCESS);
        CHECK(g32(gfn) > 0);
        uint64_t gfmts = galloc(g32(gfn) * sizeof(VkSurfaceFormatKHR));
        CHECK(VKR(G("vkGetPhysicalDeviceSurfaceFormatsKHR", pds[i], surface, gfn, gfmts)) >= 0);
        VkSurfaceFormatKHR fmt;
        memcpy(&fmt, g_mem + gfmts, sizeof fmt);
        CHECK_EQ(g32(gfn), 2);
        CHECK_EQ(fmt.format, VK_FORMAT_R8G8B8A8_SRGB);
        CHECK_EQ(g32(gfmts + 8), VK_FORMAT_R8G8B8A8_UNORM);
        rl_st32(g_mem, gfn, 1);
        CHECK_EQ(VKR(G("vkGetPhysicalDeviceSurfaceFormatsKHR", pds[i], surface, gfn, gfmts)), VK_INCOMPLETE);
        CHECK_EQ(g32(gfn), 1);
        uint64_t gmn = galloc(4), gmodes = galloc(16);
        CHECK_EQ(VKR(G("vkGetPhysicalDeviceSurfacePresentModesKHR", pds[i], surface, gmn, 0)), VK_SUCCESS);
        CHECK_EQ(g32(gmn), 1);
        rl_st32(g_mem, gmn, 4);
        CHECK_EQ(VKR(G("vkGetPhysicalDeviceSurfacePresentModesKHR", pds[i], surface, gmn, gmodes)), VK_SUCCESS);
        CHECK_EQ(g32(gmn), 1);
        CHECK_EQ(g32(gmodes), VK_PRESENT_MODE_FIFO_KHR);
        rl_st32(g_mem, gmn, 0);
        CHECK_EQ(VKR(G("vkGetPhysicalDeviceSurfacePresentModesKHR", pds[i], surface, gmn, gmodes)), VK_INCOMPLETE);
        const char *dexts[] = { "VK_KHR_swapchain" };
        uint64_t dev = make_device(pds[i], qf, dexts, 1);
        CHECK(dev != 0);
        VkSwapchainCreateInfoKHR swci = {
            .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
            .surface = (VkSurfaceKHR)GP(surface),
            .minImageCount = caps.minImageCount,
            .imageFormat = fmt.format,
            .imageColorSpace = fmt.colorSpace,
            .imageExtent = { 64, 64 },
            .imageArrayLayers = 1,
            .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .preTransform = VK_SURFACE_TRANSFORM_INHERIT_BIT_KHR,
            .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
            .presentMode = VK_PRESENT_MODE_FIFO_KHR,
            .clipped = VK_TRUE,
        };
        uint64_t gsw = galloc(8);
        CHECK_EQ(VKR(G("vkCreateSwapchainKHR", dev, gput(&swci, sizeof swci), 0, gsw)), VK_SUCCESS);
        uint64_t sw = g64(gsw);
        uint64_t gin = galloc(4);
        CHECK_EQ(VKR(G("vkGetSwapchainImagesKHR", dev, sw, gin, 0)), VK_SUCCESS);
        CHECK(g32(gin) >= 1);
        uint64_t gimgs = galloc(8ull * g32(gin));
        CHECK_EQ(VKR(G("vkGetSwapchainImagesKHR", dev, sw, gin, gimgs)), VK_SUCCESS);
        VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        uint64_t gf = galloc(8);
        CHECK_EQ(VKR(G("vkCreateFence", dev, gput(&fci, sizeof fci), 0, gf)), VK_SUCCESS);
        uint64_t fence = g64(gf);
        uint64_t gidx = galloc(4);
        int32_t ar = VKR(G("vkAcquireNextImageKHR", dev, sw, UINT64_MAX, 0, fence, gidx));
        CHECK(ar == VK_SUCCESS || ar == VK_SUBOPTIMAL_KHR);
        CHECK_EQ(VKR(G("vkWaitForFences", dev, 1, gput(&fence, 8), VK_TRUE, UINT64_MAX)), VK_SUCCESS);
        uint32_t idx = g32(gidx);
        uint64_t image = g64(gimgs + 8ull * idx);
        uint64_t gq = galloc(8);
        G("vkGetDeviceQueue", dev, qf, 0, gq);
        uint64_t queue = g64(gq);
        VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qf };
        uint64_t gpool = galloc(8);
        CHECK_EQ(VKR(G("vkCreateCommandPool", dev, gput(&pci, sizeof pci), 0, gpool)), VK_SUCCESS);
        VkCommandBufferAllocateInfo cai = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = (VkCommandPool)GP(g64(gpool)),
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        uint64_t gcb = galloc(8);
        CHECK_EQ(VKR(G("vkAllocateCommandBuffers", dev, gput(&cai, sizeof cai), gcb)), VK_SUCCESS);
        uint64_t cb = g64(gcb);
        VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        CHECK_EQ(VKR(G("vkBeginCommandBuffer", cb, gput(&bi, sizeof bi))), VK_SUCCESS);
        barrier(cb, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
        VkClearColorValue color = { .float32 = { 0.0f, 0.5f, 1.0f, 1.0f } };
        VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        G("vkCmdClearColorImage", cb, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, gput(&color, sizeof color), 1, gput(&range, sizeof range));
        barrier(cb, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0);
        CHECK_EQ(VKR(G("vkEndCommandBuffer", cb)), VK_SUCCESS);
        VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = GP(gput(&cb, 8)) };
        CHECK_EQ(VKR(G("vkQueueSubmit", queue, 1, gput(&si, sizeof si), 0)), VK_SUCCESS);
        CHECK_EQ(VKR(G("vkQueueWaitIdle", queue)), VK_SUCCESS);
        uint64_t gres = galloc(4);
        VkPresentInfoKHR pi = {
            .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
            .swapchainCount = 1,
            .pSwapchains = GP(gput(&sw, 8)),
            .pImageIndices = GP(gput(&idx, 4)),
            .pResults = GP(gres),
        };
        char cap[512];
        const char *tmp = getenv("TMPDIR");
        snprintf(cap, sizeof cap, "%s/relift-vk-capture-%d", tmp && *tmp ? tmp : "/tmp", (int)getpid());
        rl_vk_capture(cap);
        int32_t pr = VKR(G("vkQueuePresentKHR", queue, gput(&pi, sizeof pi)));
        rl_vk_capture(NULL);
        CHECK(pr == VK_SUCCESS || pr == VK_SUBOPTIMAL_KHR);
        CHECK(capture_is_the_clear_color(cap, fmt.format));
        CHECK(VKR(g32(gres)) == VK_SUCCESS || VKR(g32(gres)) == VK_SUBOPTIMAL_KHR);
        t_note("  %s: presented image %u of %u (%dx%d swapchain, format %d)\n", name, idx, g32(gin), 64, 64, fmt.format);
        uint32_t hw = 0, hh = 0, made = 0;
        CHECK(rl_vk_swapchain_host(sw, &hw, &hh, &made));
        CHECK_EQ(hw, 64);
        CHECK_EQ(hh, 64);
        CHECK_EQ(made, 1);
        g_host_w = 200;
        g_host_h = 90;
        g_host_gen++;
        CHECK_EQ(VKR(G("vkWaitForFences", dev, 1, gput(&fence, 8), VK_TRUE, UINT64_MAX)), VK_SUCCESS);
        CHECK_EQ(VKR(G("vkResetFences", dev, 1, gput(&fence, 8))), VK_SUCCESS);
        CHECK_EQ(VKR(G("vkAcquireNextImageKHR", dev, sw, UINT64_MAX, 0, fence, gidx)), VK_SUCCESS);
        CHECK_EQ(VKR(G("vkWaitForFences", dev, 1, gput(&fence, 8), VK_TRUE, UINT64_MAX)), VK_SUCCESS);
        CHECK(rl_vk_swapchain_host(sw, &hw, &hh, &made));
        CHECK_EQ(hw, 200);
        CHECK_EQ(hh, 90);
        CHECK_EQ(made, 2);
        idx = g32(gidx);
        image = g64(gimgs + 8ull * idx);
        CHECK_EQ(VKR(G("vkResetCommandBuffer", cb, 0)), VK_SUCCESS);
        CHECK_EQ(VKR(G("vkBeginCommandBuffer", cb, gput(&bi, sizeof bi))), VK_SUCCESS);
        barrier(cb, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0, 0);
        CHECK_EQ(VKR(G("vkEndCommandBuffer", cb)), VK_SUCCESS);
        CHECK_EQ(VKR(G("vkQueueSubmit", queue, 1, gput(&si, sizeof si), 0)), VK_SUCCESS);
        pi.pImageIndices = GP(gput(&idx, 4));
        int64_t before = mono_ns();
        uint64_t frames = vi_guest_frames();
        CHECK_EQ(VKR(G("vkQueuePresentKHR", queue, gput(&pi, sizeof pi))), VK_SUCCESS);
        CHECK_EQ(vi_guest_frames(), frames + 1);
        CHECK_EQ(VKR(G("vkResetFences", dev, 1, gput(&fence, 8))), VK_SUCCESS);
        CHECK_EQ(VKR(G("vkAcquireNextImageKHR", dev, sw, 0, 0, fence, gidx)), VK_NOT_READY);
        CHECK_EQ(VKR(G("vkAcquireNextImageKHR", dev, sw, UINT64_MAX, 0, fence, gidx)), VK_SUCCESS);
        CHECK(mono_ns() >= vi_vsync_after(before));
        CHECK(g32(gidx) != idx);
        CHECK_EQ(VKR(G("vkWaitForFences", dev, 1, gput(&fence, 8), VK_TRUE, UINT64_MAX)), VK_SUCCESS);
        CHECK_EQ(VKR(G("vkDeviceWaitIdle", dev)), VK_SUCCESS);
        G("vkDestroyCommandPool", dev, g64(gpool), 0);
        G("vkDestroyFence", dev, fence, 0);
        G("vkDestroySwapchainKHR", dev, sw, 0);
        G("vkDestroyDevice", dev, 0);
        presented++;
    }
    G("vkDestroySurfaceKHR", g_inst, surface, 0);
    G("vkDestroyInstance", g_inst, 0);
    CHECK(presented > 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
}

static int g_recreates, g_recreate_ready_after;
static PFN_vkAcquireNextImageKHR g_real_acquire;
static int g_lose_acquires;

static int32_t lost_recreate(void *user, void *host_instance, void *gipa, uint64_t surface, uint64_t *fresh)
{
    (void)user;
    (void)surface;
    if (++g_recreates < g_recreate_ready_after)
        return VK_NOT_READY;
    return headless_surface(host_instance, gipa, fresh);
}

static VkResult losing_acquire(VkDevice dev, VkSwapchainKHR sw, uint64_t timeout, VkSemaphore sem, VkFence fence, uint32_t *i)
{
    if (g_lose_acquires > 0) {
        g_lose_acquires--;
        return VK_ERROR_SURFACE_LOST_KHR;
    }
    return g_real_acquire(dev, sw, timeout, sem, fence, i);
}

static rl_vk_surface_provider g_losable = { .instance_extensions = g_headless_exts, .create = headless_create, .recreate = lost_recreate };

static VkResult vi_surface_offered(bool *offered)
{
    *offered = false;
    uint64_t gn = galloc(4);
    VkResult vr = VKR(G("vkEnumerateInstanceExtensionProperties", 0, gn, 0));
    if (vr != VK_SUCCESS)
        return vr;
    uint64_t props = galloc(g32(gn) * sizeof(VkExtensionProperties));
    vr = VKR(G("vkEnumerateInstanceExtensionProperties", 0, gn, props));
    if (vr != VK_SUCCESS)
        return vr;
    for (uint32_t i = 0; i < g32(gn); i++)
        if (!strcmp((const char *)g_mem + props + i * sizeof(VkExtensionProperties), "VK_NN_vi_surface"))
            *offered = true;
    return VK_SUCCESS;
}

TEST(vk_a_lost_host_surface_is_made_again_behind_the_guest)
{
    CHECK_EQ(boot(&g_losable), 0);
    bool offered;
    CHECK_EQ(vi_surface_offered(&offered), VK_SUCCESS);
    if (!T_NEED_FEATURE("headless surface extensions", offered))
        return;
    const char *exts[] = { "VK_KHR_surface", "VK_NN_vi_surface" };
    CHECK(make_instance(exts, 2, 0) != 0);
    VkViSurfaceCreateInfoNN sci = { .sType = VK_STRUCTURE_TYPE_VI_SURFACE_CREATE_INFO_NN, .window = GP(galloc(64)) };
    uint64_t gs = galloc(8);
    CHECK_EQ(VKR(G("vkCreateViSurfaceNN", g_inst, gput(&sci, sizeof sci), 0, gs)), VK_SUCCESS);
    uint64_t surface = g64(gs);
    uint64_t pds[8];
    uint32_t np = physical_devices(pds, 8);
    CHECK(np > 0);
    unsigned tested = 0;
    for (uint32_t p = 0; p < np && !tested; p++) {
        uint32_t qf = queue_family(pds[p], VK_QUEUE_GRAPHICS_BIT);
        uint64_t gsup = galloc(4);
        if (qf == UINT32_MAX)
            continue;
        CHECK_EQ(VKR(G("vkGetPhysicalDeviceSurfaceSupportKHR", pds[p], qf, surface, gsup)), VK_SUCCESS);
        if (!g32(gsup))
            continue;
        const char *dexts[] = { "VK_KHR_swapchain" };
        uint64_t dev = make_device(pds[p], qf, dexts, 1);
        CHECK(dev != 0);
        VkSwapchainCreateInfoKHR swci = {
            .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
            .surface = (VkSurfaceKHR)GP(surface),
            .minImageCount = 2,
            .imageFormat = VK_FORMAT_R8G8B8A8_UNORM,
            .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
            .imageExtent = { 64, 64 },
            .imageArrayLayers = 1,
            .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .preTransform = VK_SURFACE_TRANSFORM_INHERIT_BIT_KHR,
            .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
            .presentMode = VK_PRESENT_MODE_FIFO_KHR,
            .clipped = VK_TRUE,
        };
        uint64_t gsw = galloc(8);
        CHECK_EQ(VKR(G("vkCreateSwapchainKHR", dev, gput(&swci, sizeof swci), 0, gsw)), VK_SUCCESS);
        uint64_t sw = g64(gsw);
        vkf_obj *d = vkf_obj_of(dev, VKG_KIND_VkDevice);
        g_real_acquire = (PFN_vkAcquireNextImageKHR)d->fns->f[VKG_vkAcquireNextImageKHR];
        d->fns->f[VKG_vkAcquireNextImageKHR] = (void (*)(void))losing_acquire;
        g_recreates = 0;
        g_recreate_ready_after = 3;
        g_lose_acquires = 1;
        VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        uint64_t gf = galloc(8);
        CHECK_EQ(VKR(G("vkCreateFence", dev, gput(&fci, sizeof fci), 0, gf)), VK_SUCCESS);
        uint64_t fence = g64(gf), gidx = galloc(4);
        uint32_t made0 = 0, hw, hh;
        CHECK(rl_vk_swapchain_host(sw, &hw, &hh, &made0));
        CHECK_EQ(VKR(G("vkAcquireNextImageKHR", dev, sw, 0, 0, fence, gidx)), VK_NOT_READY);
        CHECK_EQ(g_recreates, 1);
        CHECK_EQ(VKR(G("vkAcquireNextImageKHR", dev, sw, UINT64_MAX, 0, fence, gidx)), VK_SUCCESS);
        CHECK_EQ(g_recreates, 3);
        uint32_t made = 0;
        CHECK(rl_vk_swapchain_host(sw, &hw, &hh, &made));
        CHECK_EQ(made, made0 + 1);
        CHECK_EQ(VKR(G("vkWaitForFences", dev, 1, gput(&fence, 8), VK_TRUE, UINT64_MAX)), VK_SUCCESS);
        uint64_t gq = galloc(8);
        G("vkGetDeviceQueue", dev, qf, 0, gq);
        uint64_t queue = g64(gq);
        uint32_t idx = g32(gidx);
        VkPresentInfoKHR pi = {
            .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
            .swapchainCount = 1,
            .pSwapchains = GP(gput(&sw, 8)),
            .pImageIndices = GP(gput(&idx, 4)),
        };
        int32_t pr = VKR(G("vkQueuePresentKHR", queue, gput(&pi, sizeof pi)));
        CHECK(pr == VK_SUCCESS);
        d->fns->f[VKG_vkAcquireNextImageKHR] = (void (*)(void))g_real_acquire;
        CHECK_EQ(VKR(G("vkDeviceWaitIdle", dev)), VK_SUCCESS);
        G("vkDestroyFence", dev, fence, 0);
        G("vkDestroySwapchainKHR", dev, sw, 0);
        G("vkDestroyDevice", dev, 0);
        tested++;
    }
    G("vkDestroySurfaceKHR", g_inst, surface, 0);
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
    (void)T_NEED_FEATURE("headless surface presentation", tested != 0);
}

static VkResult failing_semaphore(VkDevice dev, const VkSemaphoreCreateInfo *ci, const VkAllocationCallbacks *a, VkSemaphore *out)
{
    (void)dev;
    (void)ci;
    (void)a;
    (void)out;
    return VK_ERROR_OUT_OF_HOST_MEMORY;
}

TEST(vk_a_host_swapchain_without_its_semaphores_is_an_error)
{
    CHECK_EQ(boot(&g_losable), 0);
    bool offered;
    CHECK_EQ(vi_surface_offered(&offered), VK_SUCCESS);
    if (!T_NEED_FEATURE("headless surface extensions", offered))
        return;
    const char *exts[] = { "VK_KHR_surface", "VK_NN_vi_surface" };
    CHECK(make_instance(exts, 2, 0) != 0);
    VkViSurfaceCreateInfoNN sci = { .sType = VK_STRUCTURE_TYPE_VI_SURFACE_CREATE_INFO_NN, .window = GP(galloc(64)) };
    uint64_t gs = galloc(8);
    CHECK_EQ(VKR(G("vkCreateViSurfaceNN", g_inst, gput(&sci, sizeof sci), 0, gs)), VK_SUCCESS);
    uint64_t surface = g64(gs);
    uint64_t pds[8];
    uint32_t np = physical_devices(pds, 8);
    CHECK(np > 0);
    unsigned tested = 0;
    for (uint32_t p = 0; p < np && !tested; p++) {
        uint32_t qf = queue_family(pds[p], VK_QUEUE_GRAPHICS_BIT);
        uint64_t gsup = galloc(4);
        if (qf == UINT32_MAX)
            continue;
        CHECK_EQ(VKR(G("vkGetPhysicalDeviceSurfaceSupportKHR", pds[p], qf, surface, gsup)), VK_SUCCESS);
        if (!g32(gsup))
            continue;
        const char *dexts[] = { "VK_KHR_swapchain" };
        uint64_t dev = make_device(pds[p], qf, dexts, 1);
        CHECK(dev != 0);
        VkSwapchainCreateInfoKHR swci = {
            .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
            .surface = (VkSurfaceKHR)GP(surface),
            .minImageCount = 2,
            .imageFormat = VK_FORMAT_R8G8B8A8_UNORM,
            .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
            .imageExtent = { 64, 64 },
            .imageArrayLayers = 1,
            .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .preTransform = VK_SURFACE_TRANSFORM_INHERIT_BIT_KHR,
            .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
            .presentMode = VK_PRESENT_MODE_FIFO_KHR,
            .clipped = VK_TRUE,
        };
        vkf_obj *d = vkf_obj_of(dev, VKG_KIND_VkDevice);
        void (*real)(void) = d->fns->f[VKG_vkCreateSemaphore];
        d->fns->f[VKG_vkCreateSemaphore] = (void (*)(void))failing_semaphore;
        uint64_t gsw = galloc(8);
        CHECK(VKR(G("vkCreateSwapchainKHR", dev, gput(&swci, sizeof swci), 0, gsw)) < 0);
        d->fns->f[VKG_vkCreateSemaphore] = real;
        CHECK_EQ(VKR(G("vkCreateSwapchainKHR", dev, gput(&swci, sizeof swci), 0, gsw)), VK_SUCCESS);
        G("vkDestroySwapchainKHR", dev, g64(gsw), 0);
        G("vkDestroyDevice", dev, 0);
        tested++;
    }
    G("vkDestroySurfaceKHR", g_inst, surface, 0);
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
    (void)T_NEED_FEATURE("headless surface presentation", tested != 0);
}

static PFN_vkQueuePresentKHR g_real_present;
static uint32_t g_suboptimal_presents;

static VkResult suboptimal_present(VkQueue q, const VkPresentInfoKHR *pi)
{
    VkResult r = g_real_present(q, pi);
    if (++g_suboptimal_presents >= 4 && rl_touchpad_paused())
        rl_touchpad_back();
    return r == VK_SUCCESS ? VK_SUBOPTIMAL_KHR : r;
}

static void *resume_later(void *arg)
{
    (void)arg;
    struct timespec d = { 0, 50000000 };
    for (int i = 0; i < 60 && rl_touchpad_paused(); i++)
        nanosleep(&d, NULL);
    if (rl_touchpad_paused())
        rl_touchpad_back();
    return NULL;
}

static const rl_touchpad_item g_pause_items[] = { { .shape = RL_TOUCHPAD_MENU, .x = 0.5f, .y = 0.05f, .w = 0.1f, .h = 0.05f } };
static const rl_touchpad_guest g_pause_guest = {
    .name = "vktest",
    .picture_width = 64,
    .picture_height = 64,
    .portrait = { 64, 64, g_pause_items, 1, NULL, 0, false, false },
    .landscape = { 64, 64, g_pause_items, 1, NULL, 0, false, false },
};

TEST(vk_a_paused_frame_repaints_through_suboptimal_presents)
{
    CHECK_EQ(boot(&g_losable), 0);
    bool offered;
    CHECK_EQ(vi_surface_offered(&offered), VK_SUCCESS);
    if (!T_NEED_FEATURE("headless surface extensions", offered))
        return;
    rl_touchpad_declare(&g_pause_guest);
    rl_touchpad_set_touch_screen(true);
    rl_touchpad_view(64, 64, 1.0f, NULL);
    const char *exts[] = { "VK_KHR_surface", "VK_NN_vi_surface" };
    CHECK(make_instance(exts, 2, 0) != 0);
    VkViSurfaceCreateInfoNN sci = { .sType = VK_STRUCTURE_TYPE_VI_SURFACE_CREATE_INFO_NN, .window = GP(galloc(64)) };
    uint64_t gs = galloc(8);
    CHECK_EQ(VKR(G("vkCreateViSurfaceNN", g_inst, gput(&sci, sizeof sci), 0, gs)), VK_SUCCESS);
    uint64_t surface = g64(gs);
    uint64_t pds[8];
    uint32_t np = physical_devices(pds, 8);
    CHECK(np > 0);
    unsigned tested = 0;
    for (uint32_t p = 0; p < np && !tested; p++) {
        uint32_t qf = queue_family(pds[p], VK_QUEUE_GRAPHICS_BIT);
        uint64_t gsup = galloc(4);
        if (qf == UINT32_MAX)
            continue;
        CHECK_EQ(VKR(G("vkGetPhysicalDeviceSurfaceSupportKHR", pds[p], qf, surface, gsup)), VK_SUCCESS);
        if (!g32(gsup))
            continue;
        const char *dexts[] = { "VK_KHR_swapchain" };
        uint64_t dev = make_device(pds[p], qf, dexts, 1);
        CHECK(dev != 0);
        VkSwapchainCreateInfoKHR swci = {
            .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
            .surface = (VkSurfaceKHR)GP(surface),
            .minImageCount = 2,
            .imageFormat = VK_FORMAT_R8G8B8A8_UNORM,
            .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
            .imageExtent = { 64, 64 },
            .imageArrayLayers = 1,
            .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .preTransform = VK_SURFACE_TRANSFORM_INHERIT_BIT_KHR,
            .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
            .presentMode = VK_PRESENT_MODE_FIFO_KHR,
            .clipped = VK_TRUE,
        };
        uint64_t gsw = galloc(8);
        CHECK_EQ(VKR(G("vkCreateSwapchainKHR", dev, gput(&swci, sizeof swci), 0, gsw)), VK_SUCCESS);
        uint64_t sw = g64(gsw);
        vkf_obj *d = vkf_obj_of(dev, VKG_KIND_VkDevice);
        g_real_present = (PFN_vkQueuePresentKHR)d->fns->f[VKG_vkQueuePresentKHR];
        d->fns->f[VKG_vkQueuePresentKHR] = (void (*)(void))suboptimal_present;
        VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        uint64_t gf = galloc(8);
        CHECK_EQ(VKR(G("vkCreateFence", dev, gput(&fci, sizeof fci), 0, gf)), VK_SUCCESS);
        uint64_t fence = g64(gf), gidx = galloc(4);
        CHECK_EQ(VKR(G("vkAcquireNextImageKHR", dev, sw, UINT64_MAX, 0, fence, gidx)), VK_SUCCESS);
        CHECK_EQ(VKR(G("vkWaitForFences", dev, 1, gput(&fence, 8), VK_TRUE, UINT64_MAX)), VK_SUCCESS);
        uint64_t gq = galloc(8);
        G("vkGetDeviceQueue", dev, qf, 0, gq);
        uint64_t queue = g64(gq);
        uint32_t idx = g32(gidx), made0 = 0, made = 0, hw, hh;
        CHECK(rl_vk_swapchain_host(sw, &hw, &hh, &made0));
        VkPresentInfoKHR pi = {
            .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
            .swapchainCount = 1,
            .pSwapchains = GP(gput(&sw, 8)),
            .pImageIndices = GP(gput(&idx, 4)),
        };
        g_suboptimal_presents = 0;
        rl_app_set_game(1);
        rl_touchpad_back();
        CHECK(rl_touchpad_paused());
        pthread_t watchdog;
        CHECK_EQ(pthread_create(&watchdog, NULL, resume_later, NULL), 0);
        CHECK_EQ(VKR(G("vkQueuePresentKHR", queue, gput(&pi, sizeof pi))), VK_SUCCESS);
        pthread_join(watchdog, NULL);
        CHECK(!rl_touchpad_paused());
        rl_app_set_game(0);
        CHECK(rl_vk_swapchain_repaints(sw) >= 3);
        CHECK(g_suboptimal_presents >= 4);
        CHECK(rl_vk_swapchain_host(sw, &hw, &hh, &made));
        CHECK_EQ(made, made0);
        d->fns->f[VKG_vkQueuePresentKHR] = (void (*)(void))g_real_present;
        CHECK_EQ(VKR(G("vkDeviceWaitIdle", dev)), VK_SUCCESS);
        G("vkDestroyFence", dev, fence, 0);
        G("vkDestroySwapchainKHR", dev, sw, 0);
        G("vkDestroyDevice", dev, 0);
        tested++;
    }
    G("vkDestroySurfaceKHR", g_inst, surface, 0);
    G("vkDestroyInstance", g_inst, 0);
    rl_touchpad_reset();
    CHECK_EQ(rl_vk_live_handles(), 0);
    (void)T_NEED_FEATURE("headless surface presentation", tested != 0);
}

TEST(vk_bad_handles_and_unknown_structs)
{
    CHECK_EQ(boot(NULL), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    CHECK_EQ(VKR(G("vkEnumeratePhysicalDevices", 0x1234, galloc(4), 0)), VK_ERROR_UNKNOWN);
    CHECK_EQ(VKR(G("vkCmdDraw", g_inst, 3, 1, 0, 0)), VK_ERROR_UNKNOWN);
    uint64_t pds[8];
    CHECK(physical_devices(pds, 8) > 0);
    uint64_t dev = make_device(pds[0], queue_family(pds[0], 0), NULL, 0);
    CHECK(dev != 0);
    uint64_t unknown[4] = { 0x7FFF0000u, 0, 0, 0 };
    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = GP(gput(unknown, sizeof unknown)),
        .size = 256,
        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
    };
    uint64_t gb = galloc(8);
    CHECK_EQ(VKR(G("vkCreateBuffer", dev, gput(&bci, sizeof bci), 0, gb)), VK_SUCCESS);
    CHECK(g64(gb) != 0);
    G("vkDestroyBuffer", dev, g64(gb), 0);
    uint64_t gdpa = gipa(g_inst, "vkGetDeviceProcAddr");
    CHECK(gdpa != 0);
    uint64_t args[2] = { dev, gstr("vkCmdDraw") };
    CHECK_EQ(gcall_addr(gdpa, args, 2), rl_vk_guest_addr("vkCmdDraw"));
    args[1] = gstr("vkCreateInstance");
    CHECK_EQ(gcall_addr(gdpa, args, 2), 0);
    G("vkDestroyDevice", dev, 0);
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
}

static void check_switch_family(const VkQueueFamilyProperties *p)
{
    CHECK_EQ(p->queueFlags, VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT | VK_QUEUE_SPARSE_BINDING_BIT);
    CHECK_EQ(p->queueCount, 16);
    CHECK_EQ(p->timestampValidBits, 64);
    CHECK_EQ(p->minImageTransferGranularity.width, 1);
    CHECK_EQ(p->minImageTransferGranularity.height, 1);
    CHECK_EQ(p->minImageTransferGranularity.depth, 1);
}

TEST(vk_queue_families_are_the_switch_layout)
{
    CHECK_EQ(boot(NULL), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pds[8];
    uint32_t n = physical_devices(pds, 8);
    CHECK(n > 0);
    for (uint32_t d = 0; d < n; d++) {
        uint64_t gn = galloc(4);
        G("vkGetPhysicalDeviceQueueFamilyProperties", pds[d], gn, 0);
        CHECK_EQ(g32(gn), 1);
        uint64_t arr = galloc(4 * sizeof(VkQueueFamilyProperties));
        rl_st32(g_mem, gn, 4);
        G("vkGetPhysicalDeviceQueueFamilyProperties", pds[d], gn, arr);
        CHECK_EQ(g32(gn), 1);
        VkQueueFamilyProperties p;
        memcpy(&p, g_mem + arr, sizeof p);
        check_switch_family(&p);
        VkQueueFamilyProperties2 p2[2] = {
            { .sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2 },
            { .sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2 },
        };
        uint64_t g2 = gput(p2, sizeof p2);
        rl_st32(g_mem, gn, 2);
        G("vkGetPhysicalDeviceQueueFamilyProperties2KHR", pds[d], gn, g2);
        CHECK_EQ(g32(gn), 1);
        memcpy(&p, g_mem + g2 + offsetof(VkQueueFamilyProperties2, queueFamilyProperties), sizeof p);
        check_switch_family(&p);
        float prio[16];
        for (unsigned i = 0; i < 16; i++)
            prio[i] = 1.0f;
        VkDeviceQueueCreateInfo qci = {
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueCount = 16,
            .pQueuePriorities = GP(gput(prio, sizeof prio)),
        };
        VkDeviceCreateInfo dci = {
            .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
            .queueCreateInfoCount = 1,
            .pQueueCreateInfos = GP(gput(&qci, sizeof qci)),
        };
        uint64_t out = galloc(8);
        CHECK_EQ(VKR(G("vkCreateDevice", pds[d], gput(&dci, sizeof dci), 0, out)), VK_SUCCESS);
        uint64_t dev = g64(out);
        uint64_t gq = galloc(8);
        for (unsigned i = 0; i < 16; i++) {
            rl_st64(g_mem, gq, 0);
            G("vkGetDeviceQueue", dev, 0, i, gq);
            CHECK(g64(gq) != 0);
            CHECK_EQ(VKR(G("vkQueueSubmit", g64(gq), 0, 0, 0)), VK_SUCCESS);
            CHECK_EQ(VKR(G("vkQueueWaitIdle", g64(gq))), VK_SUCCESS);
        }
        VkDeviceQueueInfo2 qi2 = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2, .queueIndex = 15 };
        rl_st64(g_mem, gq, 0);
        G("vkGetDeviceQueue2", dev, gput(&qi2, sizeof qi2), gq);
        CHECK(g64(gq) != 0);
        rl_st64(g_mem, gq, 1);
        G("vkGetDeviceQueue", dev, 0, 16, gq);
        CHECK_EQ(g64(gq), 0);
        CHECK_EQ(VKR(G("vkDeviceWaitIdle", dev)), VK_SUCCESS);
        G("vkDestroyDevice", dev, 0);
        qci.queueFamilyIndex = 1;
        qci.queueCount = 1;
        dci.pQueueCreateInfos = GP(gput(&qci, sizeof qci));
        CHECK_EQ(VKR(G("vkCreateDevice", pds[d], gput(&dci, sizeof dci), 0, out)), VK_ERROR_INITIALIZATION_FAILED);
    }
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
}

TEST(vk_one_physical_device_that_presents_headless)
{
    CHECK_EQ(boot(rl_vk_headless_surfaces()), 0);
    const char *exts[] = { "VK_KHR_surface", "VK_NN_vi_surface" };
    CHECK(make_instance(exts, 2, 0) != 0);
    uint64_t pds[8];
    CHECK_EQ(physical_devices(pds, 8), 1);
    uint64_t gn = galloc(4);
    CHECK_EQ(VKR(G("vkEnumeratePhysicalDeviceGroups", g_inst, gn, 0)), VK_SUCCESS);
    CHECK_EQ(g32(gn), 1);
    VkPhysicalDeviceGroupProperties grp[2] = {
        { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES },
        { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES },
    };
    uint64_t gg = gput(grp, sizeof grp);
    rl_st32(g_mem, gn, 2);
    CHECK_EQ(VKR(G("vkEnumeratePhysicalDeviceGroupsKHR", g_inst, gn, gg)), VK_SUCCESS);
    CHECK_EQ(g32(gn), 1);
    CHECK_EQ(g32(gg + offsetof(VkPhysicalDeviceGroupProperties, physicalDeviceCount)), 1);
    CHECK_EQ(g64(gg + offsetof(VkPhysicalDeviceGroupProperties, physicalDevices)), pds[0]);
    rl_st32(g_mem, gn, 0);
    CHECK_EQ(VKR(G("vkEnumeratePhysicalDevices", g_inst, gn, galloc(8))), VK_INCOMPLETE);
    VkViSurfaceCreateInfoNN sci = { .sType = VK_STRUCTURE_TYPE_VI_SURFACE_CREATE_INFO_NN, .window = GP(galloc(64)) };
    uint64_t gs = galloc(8);
    CHECK_EQ(VKR(G("vkCreateViSurfaceNN", g_inst, gput(&sci, sizeof sci), 0, gs)), VK_SUCCESS);
    uint64_t gsup = galloc(4);
    CHECK_EQ(VKR(G("vkGetPhysicalDeviceSurfaceSupportKHR", pds[0], 0, g64(gs), gsup)), VK_SUCCESS);
    CHECK_EQ(g32(gsup), VK_TRUE);
    uint64_t gcaps = galloc(sizeof(VkSurfaceCapabilitiesKHR));
    CHECK_EQ(VKR(G("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", pds[0], g64(gs), gcaps)), VK_SUCCESS);
    G("vkDestroySurfaceKHR", g_inst, g64(gs), 0);
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
}

static const rl_window_backend surface_test_backend;
static rl_window surface_test_window;
static uint32_t surface_test_opened, surface_test_closed, surface_test_destroyed;
static uint64_t surface_test_next;

static int surface_test_init(void) { return 0; }
static void surface_test_loop(bool (*done)(void *), void *user) { (void)done; (void)user; }
static void surface_test_wake(void) {}

static rl_window *surface_test_open(const char *title, uint32_t width, uint32_t height)
{
    (void)title;
    (void)width;
    (void)height;
    surface_test_window = (rl_window){ .b = &surface_test_backend, .generation = 42 };
    surface_test_opened++;
    return &surface_test_window;
}

static void surface_test_close(rl_window *window)
{
    CHECK(window == &surface_test_window);
    surface_test_closed++;
}

static void surface_test_size(rl_window *window, uint32_t *width, uint32_t *height)
{
    (void)window;
    *width = 640;
    *height = 480;
}

static const char *const *surface_test_extensions(void)
{
    static const char *const exts[] = { VK_KHR_SURFACE_EXTENSION_NAME, NULL };
    return exts;
}

static int32_t surface_test_create(rl_window *window, void *instance, uint64_t *surface)
{
    if (window != &surface_test_window || !instance)
        return VK_ERROR_INITIALIZATION_FAILED;
    *surface = ++surface_test_next;
    return VK_SUCCESS;
}

static const rl_window_backend surface_test_backend = {
    .name = "surface test",
    .init = surface_test_init, .run = surface_test_loop, .wake = surface_test_wake,
    .open = surface_test_open, .close = surface_test_close, .size = surface_test_size,
    .vulkan_extensions = surface_test_extensions, .vulkan_surface = surface_test_create,
};

static void VKAPI_PTR surface_test_destroy(VkInstance instance, VkSurfaceKHR surface,
                                          const VkAllocationCallbacks *alloc)
{
    (void)instance;
    (void)alloc;
    if (surface)
        surface_test_destroyed++;
}

static PFN_vkVoidFunction VKAPI_PTR surface_test_gipa(VkInstance instance, const char *name)
{
    if (instance && !strcmp(name, "vkDestroySurfaceKHR"))
        return (PFN_vkVoidFunction)surface_test_destroy;
    void *real = rl_hostlib_vulkan_gipa();
    PFN_vkGetInstanceProcAddr gipa;
    memcpy(&gipa, &real, sizeof gipa);
    return gipa ? gipa(instance, name) : NULL;
}

static void check_window_surface_lifetime(void)
{
    const rl_vk_surface_provider *provider = rl_vk_window_surfaces();
    CHECK(provider != NULL);
    PFN_vkGetInstanceProcAddr get = surface_test_gipa;
    void *opaque;
    memcpy(&opaque, &get, sizeof opaque);
    CHECK_EQ(boot_with(provider, opaque), 0);
    CHECK(make_instance((const char *[]){ VK_KHR_SURFACE_EXTENSION_NAME, "VK_NN_vi_surface" }, 2, 0));
    VkViSurfaceCreateInfoNN sci = { .sType = VK_STRUCTURE_TYPE_VI_SURFACE_CREATE_INFO_NN, .window = GP(galloc(64)) };
    uint64_t gi = gput(&sci, sizeof sci), gs = galloc(8);
    CHECK_EQ(VKR(G("vkCreateViSurfaceNN", g_inst, gi, 0, gs)), VK_SUCCESS);
    uint64_t first = g64(gs);
    CHECK_EQ(VKR(G("vkCreateViSurfaceNN", g_inst, gi, 0, gs)), VK_SUCCESS);
    uint64_t second = g64(gs);
    CHECK(first && second && first != second);
    CHECK_EQ(surface_test_opened, 1);
    G("vkDestroySurfaceKHR", g_inst, first, 0);
    CHECK_EQ(surface_test_destroyed, 1);
    CHECK_EQ(surface_test_closed, 0);
    uint32_t guest[2], host[2];
    uint64_t generation;
    provider->extent(provider->user, first, guest, host, &generation);
    CHECK_EQ(generation, 0);
    provider->extent(provider->user, second, guest, host, &generation);
    CHECK_EQ(generation, 42);
    G("vkDestroySurfaceKHR", g_inst, second, 0);
    CHECK_EQ(surface_test_closed, 1);

    for (unsigned i = 0; i < 65; i++) {
        CHECK_EQ(VKR(G("vkCreateViSurfaceNN", g_inst, gi, 0, gs)), VK_SUCCESS);
        G("vkDestroySurfaceKHR", g_inst, g64(gs), 0);
    }
    CHECK_EQ(surface_test_destroyed, 67);
    CHECK_EQ(surface_test_opened, 66);
    CHECK_EQ(surface_test_closed, 66);
    G("vkDestroyInstance", g_inst, 0);
}

static int surface_test_body(void *arg)
{
    (void)arg;
    check_window_surface_lifetime();
    return 0;
}

TEST(vk_destroying_window_surfaces_retires_their_records)
{
    const char *current = getenv(RL_WINDOW_ENV);
    char *previous = current ? strdup(current) : NULL;
    CHECK(!current || previous);
    CHECK_EQ(setenv(RL_WINDOW_ENV, "sdl3", 1), 0);
    rl_window_set_backend(&surface_test_backend);
    int rc = rl_window_main_with_code(surface_test_body, NULL, 0);
    rl_window_set_backend(NULL);
    if (previous)
        setenv(RL_WINDOW_ENV, previous, 1);
    else
        unsetenv(RL_WINDOW_ENV);
    free(previous);
    CHECK_EQ(rc, 0);
}

/* A fake host driver: the real one, with the Switch's limits changed as a test sets. */
static void *(*g_real_gipa)(void *, const char *);
static PFN_vkGetPhysicalDeviceProperties g_real_props;
static PFN_vkGetPhysicalDeviceProperties2 g_real_props2;
static PFN_vkGetPhysicalDeviceFeatures g_real_feats;
static PFN_vkGetPhysicalDeviceFeatures2 g_real_feats2;
static void (*g_tweak)(VkPhysicalDeviceLimits *);
static int g_drop_feature = -1;

static void fake_limits(VkPhysicalDeviceLimits *l)
{
    float period = l->timestampPeriod;
    *l = vkf_switch.props.limits;
    l->timestampPeriod = period;
    if (g_tweak)
        g_tweak(l);
}

static void fake_props(VkPhysicalDevice pd, VkPhysicalDeviceProperties *p)
{
    g_real_props(pd, p);
    fake_limits(&p->limits);
}

static void fake_props2(VkPhysicalDevice pd, VkPhysicalDeviceProperties2 *p)
{
    g_real_props2(pd, p);
    fake_limits(&p->properties.limits);
}

static void drop(VkPhysicalDeviceFeatures *f)
{
    if (g_drop_feature >= 0)
        ((VkBool32 *)f)[g_drop_feature] = VK_FALSE;
}

static void fake_feats(VkPhysicalDevice pd, VkPhysicalDeviceFeatures *f)
{
    g_real_feats(pd, f);
    drop(f);
}

static void fake_feats2(VkPhysicalDevice pd, VkPhysicalDeviceFeatures2 *f)
{
    g_real_feats2(pd, f);
    drop(&f->features);
}

static void *fake_gipa(void *inst, const char *name)
{
    void *r = g_real_gipa(inst, name);
    if (!r || !inst)
        return r;
    void (*f)(void) = NULL;
    if (!strcmp(name, "vkGetPhysicalDeviceProperties"))
        memcpy(&g_real_props, &r, sizeof r), f = (void (*)(void))fake_props;
    else if (!strcmp(name, "vkGetPhysicalDeviceProperties2") || !strcmp(name, "vkGetPhysicalDeviceProperties2KHR"))
        memcpy(&g_real_props2, &r, sizeof r), f = (void (*)(void))fake_props2;
    else if (!strcmp(name, "vkGetPhysicalDeviceFeatures"))
        memcpy(&g_real_feats, &r, sizeof r), f = (void (*)(void))fake_feats;
    else if (!strcmp(name, "vkGetPhysicalDeviceFeatures2") || !strcmp(name, "vkGetPhysicalDeviceFeatures2KHR"))
        memcpy(&g_real_feats2, &r, sizeof r), f = (void (*)(void))fake_feats2;
    if (f)
        memcpy(&r, &f, sizeof r);
    return r;
}

static uint64_t boot_fake(void (*tweak)(VkPhysicalDeviceLimits *), int drop_feature)
{
    void *real = rl_hostlib_vulkan_gipa();
    memcpy(&g_real_gipa, &real, sizeof real);
    g_tweak = tweak;
    g_drop_feature = drop_feature;
    void *(*fg)(void *, const char *) = fake_gipa;
    void *gipa;
    memcpy(&gipa, &fg, sizeof gipa);
    if (boot_with(NULL, gipa) != 0 || !make_instance(NULL, 0, 0))
        return 0;
    uint64_t pd = 0;
    return physical_devices(&pd, 1) ? pd : 0;
}

/* A fake host driver: the real one without VK_EXT_headless_surface (NVIDIA's), counting surface calls that reach it. */
static PFN_vkEnumerateInstanceExtensionProperties g_real_inst_exts;
static PFN_vkCreateInstance g_real_create_instance;
static PFN_vkDestroySurfaceKHR g_real_destroy_surface;
static PFN_vkGetPhysicalDeviceSurfaceFormats2KHR g_real_formats2;
static PFN_vkGetPhysicalDevicePresentRectanglesKHR g_real_rects;
static unsigned g_host_surface_calls;

static VkResult noheadless_inst_exts(const char *layer, uint32_t *n, VkExtensionProperties *p)
{
    uint32_t all = 0;
    VkResult r = g_real_inst_exts(layer, &all, NULL);
    if (r < 0)
        return r;
    VkExtensionProperties *e = calloc(all + 1, sizeof *e);
    r = g_real_inst_exts(layer, &all, e);
    uint32_t m = 0;
    for (uint32_t i = 0; i < all; i++)
        if (strcmp(e[i].extensionName, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME))
            e[m++] = e[i];
    if (!p)
        *n = m;
    else {
        uint32_t w = *n < m ? *n : m;
        memcpy(p, e, w * sizeof *e);
        r = w < m ? VK_INCOMPLETE : r;
        *n = w;
    }
    free(e);
    return r;
}

static VkResult noheadless_create_instance(const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *a, VkInstance *out)
{
    for (uint32_t i = 0; i < ci->enabledExtensionCount; i++)
        if (!strcmp(ci->ppEnabledExtensionNames[i], VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME))
            return VK_ERROR_EXTENSION_NOT_PRESENT;
    return g_real_create_instance(ci, a, out);
}

static void counting_destroy_surface(VkInstance inst, VkSurfaceKHR s, const VkAllocationCallbacks *a)
{
    if (s) {
        g_host_surface_calls++;
        g_real_destroy_surface(inst, s, a);
    }
}

static VkResult counting_formats2(VkPhysicalDevice pd, const VkPhysicalDeviceSurfaceInfo2KHR *i, uint32_t *n, VkSurfaceFormat2KHR *f)
{
    g_host_surface_calls++;
    return g_real_formats2(pd, i, n, f);
}

static VkResult counting_rects(VkPhysicalDevice pd, VkSurfaceKHR s, uint32_t *n, VkRect2D *r)
{
    g_host_surface_calls++;
    return g_real_rects(pd, s, n, r);
}

static PFN_vkGetDeviceProcAddr g_real_gdpa;
static PFN_vkCreateImage g_real_create_image;
static VkImageUsageFlags g_host_image_usage;
static PFN_vkQueueSubmit g_present_real_submit;
static uint32_t g_present_wait_count;
static VkSemaphore g_present_last_wait;
static VkPipelineStageFlags g_present_last_stage;
static PFN_vkCreateCommandPool g_present_real_create_pool;
static unsigned g_present_create_pool_attempts;

static VkResult fail_first_present_pool(VkDevice d, const VkCommandPoolCreateInfo *info,
                                        const VkAllocationCallbacks *a, VkCommandPool *pool)
{
    if (++g_present_create_pool_attempts == 1)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    return g_present_real_create_pool(d, info, a, pool);
}

static VkResult recording_present_waits(VkQueue q, uint32_t n, const VkSubmitInfo *info, VkFence fence)
{
    if (n == 1 && info->waitSemaphoreCount) {
        g_present_wait_count = info->waitSemaphoreCount;
        g_present_last_wait = info->pWaitSemaphores[g_present_wait_count - 1];
        g_present_last_stage = info->pWaitDstStageMask[g_present_wait_count - 1];
    }
    return g_present_real_submit(q, n, info, fence);
}

static VkResult recording_create_image(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *out)
{
    if (ci->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
        g_host_image_usage = ci->usage;
    return g_real_create_image(d, ci, a, out);
}

static PFN_vkVoidFunction recording_gdpa(VkDevice d, const char *name)
{
    PFN_vkVoidFunction r = g_real_gdpa(d, name);
    if (r && !strcmp(name, "vkCreateImage")) {
        memcpy(&g_real_create_image, &r, sizeof r);
        PFN_vkCreateImage f = recording_create_image;
        memcpy(&r, &f, sizeof r);
    } else if (r && !strcmp(name, "vkQueueSubmit")) {
        memcpy(&g_present_real_submit, &r, sizeof r);
        PFN_vkQueueSubmit f = recording_present_waits;
        memcpy(&r, &f, sizeof r);
    }
    return r;
}

static void *noheadless_gipa(void *inst, const char *name)
{
    if (!strcmp(name, "vkCreateHeadlessSurfaceEXT"))
        return NULL;
    void *r = g_real_gipa(inst, name);
    if (!r)
        return r;
    void (*f)(void) = NULL;
    if (!strcmp(name, "vkEnumerateInstanceExtensionProperties"))
        memcpy(&g_real_inst_exts, &r, sizeof r), f = (void (*)(void))noheadless_inst_exts;
    else if (!strcmp(name, "vkCreateInstance"))
        memcpy(&g_real_create_instance, &r, sizeof r), f = (void (*)(void))noheadless_create_instance;
    else if (!strcmp(name, "vkDestroySurfaceKHR"))
        memcpy(&g_real_destroy_surface, &r, sizeof r), f = (void (*)(void))counting_destroy_surface;
    else if (!strcmp(name, "vkGetPhysicalDeviceSurfaceFormats2KHR"))
        memcpy(&g_real_formats2, &r, sizeof r), f = (void (*)(void))counting_formats2;
    else if (!strcmp(name, "vkGetPhysicalDevicePresentRectanglesKHR"))
        memcpy(&g_real_rects, &r, sizeof r), f = (void (*)(void))counting_rects;
    else if (!strcmp(name, "vkGetDeviceProcAddr"))
        memcpy(&g_real_gdpa, &r, sizeof r), f = (void (*)(void))recording_gdpa;
    if (f)
        memcpy(&r, &f, sizeof r);
    return r;
}

static void check_offscreen_present(bool fail_first)
{
    void *real = rl_hostlib_vulkan_gipa();
    memcpy(&g_real_gipa, &real, sizeof real);
    void *(*fg)(void *, const char *) = noheadless_gipa;
    void *fake;
    memcpy(&fake, &fg, sizeof fake);
    rl_vk_surface_provider offscreen = *rl_vk_headless_surfaces();
    offscreen.extent = resizable_extent;
    g_host_w = g_host_h = 64;
    g_host_gen = 0;
    g_host_surface_calls = 0;
    CHECK_EQ(boot_with(&offscreen, fake), 0);
    uint64_t gn = galloc(4);
    CHECK_EQ(VKR(G("vkEnumerateInstanceExtensionProperties", 0, gn, 0)), VK_SUCCESS);
    uint32_t n = g32(gn);
    uint64_t props = galloc(n * sizeof(VkExtensionProperties));
    CHECK_EQ(VKR(G("vkEnumerateInstanceExtensionProperties", 0, gn, props)), VK_SUCCESS);
    bool vi = false;
    for (uint32_t i = 0; i < g32(gn); i++)
        vi = vi || !strcmp((const char *)g_mem + props + i * sizeof(VkExtensionProperties), "VK_NN_vi_surface");
    CHECK(vi);
    const char *exts[] = { "VK_KHR_surface", "VK_KHR_get_surface_capabilities2", "VK_NN_vi_surface" };
    CHECK(make_instance(exts, 3, 0) != 0);
    CHECK(gipa(g_inst, "vkCreateViSurfaceNN") != 0);
    VkViSurfaceCreateInfoNN sci = { .sType = VK_STRUCTURE_TYPE_VI_SURFACE_CREATE_INFO_NN, .window = GP(galloc(64)) };
    uint64_t gs = galloc(8);
    CHECK_EQ(VKR(G("vkCreateViSurfaceNN", g_inst, gput(&sci, sizeof sci), 0, gs)), VK_SUCCESS);
    uint64_t surface = g64(gs);
    CHECK(surface != 0);
    uint64_t pds[8];
    CHECK_EQ(physical_devices(pds, 8), 1);
    char name[256];
    device_name(pds[0], name);
    uint32_t qf = queue_family(pds[0], VK_QUEUE_GRAPHICS_BIT);
    CHECK(qf != UINT32_MAX);
    uint64_t gsup = galloc(4);
    CHECK_EQ(VKR(G("vkGetPhysicalDeviceSurfaceSupportKHR", pds[0], qf, surface, gsup)), VK_SUCCESS);
    CHECK_EQ(g32(gsup), VK_TRUE);
    uint64_t gcaps = galloc(sizeof(VkSurfaceCapabilitiesKHR));
    CHECK_EQ(VKR(G("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", pds[0], surface, gcaps)), VK_SUCCESS);
    VkSurfaceCapabilitiesKHR caps;
    memcpy(&caps, g_mem + gcaps, sizeof caps);
    CHECK_EQ(caps.currentExtent.width, 64);
    CHECK_EQ(caps.currentExtent.height, 64);
    uint64_t gfn = galloc(4), gfmts = galloc(2 * sizeof(VkSurfaceFormatKHR));
    rl_st32(g_mem, gfn, 2);
    CHECK_EQ(VKR(G("vkGetPhysicalDeviceSurfaceFormatsKHR", pds[0], surface, gfn, gfmts)), VK_SUCCESS);
    CHECK_EQ(g32(gfn), 2);
    CHECK_EQ(g32(gfmts), VK_FORMAT_R8G8B8A8_SRGB);
    VkPhysicalDeviceSurfaceInfo2KHR si2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR, .surface = (VkSurfaceKHR)GP(surface) };
    uint64_t gsi2 = gput(&si2, sizeof si2);
    CHECK_EQ(VKR(G("vkGetPhysicalDeviceSurfaceFormats2KHR", pds[0], gsi2, gfn, 0)), VK_SUCCESS);
    CHECK_EQ(g32(gfn), 2);
    VkSurfaceFormat2KHR f2[2] = { { .sType = VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR }, { .sType = VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR } };
    uint64_t gf2 = gput(f2, sizeof f2);
    CHECK_EQ(VKR(G("vkGetPhysicalDeviceSurfaceFormats2KHR", pds[0], gsi2, gfn, gf2)), VK_SUCCESS);
    CHECK_EQ(g32(gf2 + offsetof(VkSurfaceFormat2KHR, surfaceFormat)), VK_FORMAT_R8G8B8A8_SRGB);
    CHECK_EQ(g32(gf2 + sizeof(VkSurfaceFormat2KHR) + offsetof(VkSurfaceFormat2KHR, surfaceFormat)), VK_FORMAT_R8G8B8A8_UNORM);
    uint64_t grn = galloc(4), grects = galloc(4 * sizeof(VkRect2D));
    CHECK_EQ(VKR(G("vkGetPhysicalDevicePresentRectanglesKHR", pds[0], surface, grn, 0)), VK_SUCCESS);
    CHECK_EQ(g32(grn), 1);
    CHECK_EQ(VKR(G("vkGetPhysicalDevicePresentRectanglesKHR", pds[0], surface, grn, grects)), VK_SUCCESS);
    CHECK_EQ(g32(grects + offsetof(VkRect2D, extent)), 64);
    const char *dexts[] = { "VK_KHR_swapchain" };
    uint64_t dev = make_device(pds[0], qf, dexts, 1);
    CHECK(dev != 0);
    uint64_t gmodes = galloc(4);
    CHECK_EQ(VKR(G("vkGetDeviceGroupSurfacePresentModesKHR", dev, surface, gmodes)), VK_SUCCESS);
    CHECK_EQ(g32(gmodes), VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR);
    VkSwapchainCreateInfoKHR swci = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = (VkSurfaceKHR)GP(surface),
        .minImageCount = 2,
        .imageFormat = VK_FORMAT_R8G8B8A8_UNORM,
        .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
        .imageExtent = { 64, 64 },
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = VK_SURFACE_TRANSFORM_INHERIT_BIT_KHR,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR,
        .clipped = VK_TRUE,
    };
    uint64_t gsw = galloc(8);
    g_host_image_usage = 0;
    CHECK_EQ(VKR(G("vkCreateSwapchainKHR", dev, gput(&swci, sizeof swci), 0, gsw)), VK_SUCCESS);
    VkImageUsageFlags want = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                             VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                             VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    CHECK_EQ(g_host_image_usage & want, want);
    uint64_t sw = g64(gsw);
    uint64_t gin = galloc(4);
    CHECK_EQ(VKR(G("vkGetSwapchainImagesKHR", dev, sw, gin, 0)), VK_SUCCESS);
    uint64_t gimgs = galloc(8ull * g32(gin));
    CHECK_EQ(VKR(G("vkGetSwapchainImagesKHR", dev, sw, gin, gimgs)), VK_SUCCESS);
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    uint64_t gf = galloc(8);
    CHECK_EQ(VKR(G("vkCreateFence", dev, gput(&fci, sizeof fci), 0, gf)), VK_SUCCESS);
    uint64_t fence = g64(gf), gidx = galloc(4);
    CHECK_EQ(VKR(G("vkAcquireNextImageKHR", dev, sw, UINT64_MAX, 0, fence, gidx)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkWaitForFences", dev, 1, gput(&fence, 8), VK_TRUE, UINT64_MAX)), VK_SUCCESS);
    uint32_t idx = g32(gidx);
    uint64_t image = g64(gimgs + 8ull * idx);
    uint64_t gq = galloc(8);
    G("vkGetDeviceQueue", dev, qf, 0, gq);
    uint64_t queue = g64(gq);
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qf };
    uint64_t gpool = galloc(8);
    CHECK_EQ(VKR(G("vkCreateCommandPool", dev, gput(&pci, sizeof pci), 0, gpool)), VK_SUCCESS);
    VkCommandBufferAllocateInfo cai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = (VkCommandPool)GP(g64(gpool)),
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    uint64_t gcb = galloc(8);
    CHECK_EQ(VKR(G("vkAllocateCommandBuffers", dev, gput(&cai, sizeof cai), gcb)), VK_SUCCESS);
    uint64_t cb = g64(gcb);
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK_EQ(VKR(G("vkBeginCommandBuffer", cb, gput(&bi, sizeof bi))), VK_SUCCESS);
    barrier(cb, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkClearColorValue color = { .float32 = { 0.0f, 0.5f, 1.0f, 1.0f } };
    VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    G("vkCmdClearColorImage", cb, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, gput(&color, sizeof color), 1, gput(&range, sizeof range));
    barrier(cb, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0);
    CHECK_EQ(VKR(G("vkEndCommandBuffer", cb)), VK_SUCCESS);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = GP(gput(&cb, 8)) };
    CHECK_EQ(VKR(G("vkQueueSubmit", queue, 1, gput(&si, sizeof si), 0)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkQueueWaitIdle", queue)), VK_SUCCESS);
    VkSemaphore waits[17];
    VkSemaphoreCreateInfo sem_ci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    uint64_t gsem_ci = gput(&sem_ci, sizeof sem_ci), gsem = galloc(sizeof(VkSemaphore));
    for (size_t i = 0; i < sizeof waits / sizeof *waits; i++) {
        CHECK_EQ(VKR(G("vkCreateSemaphore", dev, gsem_ci, 0, gsem)), VK_SUCCESS);
        waits[i] = (VkSemaphore)GP(g64(gsem));
    }
    const uint32_t nwait = sizeof waits / sizeof *waits;
    const uint64_t gwaits = gput(waits, sizeof waits);
    VkSubmitInfo signals = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                             .signalSemaphoreCount = nwait, .pSignalSemaphores = GP(gwaits) };
    CHECK_EQ(VKR(G("vkQueueSubmit", queue, 1, gput(&signals, sizeof signals), 0)), VK_SUCCESS);
    g_present_wait_count = 0;
    VkPresentInfoKHR pi = {
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = nwait,
        .pWaitSemaphores = GP(gwaits),
        .swapchainCount = 1,
        .pSwapchains = GP(gput(&sw, 8)),
        .pImageIndices = GP(gput(&idx, 4)),
    };
    if (fail_first) {
        sci.window = GP(galloc(64));
        CHECK_EQ(VKR(G("vkCreateViSurfaceNN", g_inst, gput(&sci, sizeof sci), 0, gs)), VK_SUCCESS);
        uint64_t failed_surface = g64(gs);
        swci.surface = GP(failed_surface);
        CHECK_EQ(VKR(G("vkCreateSwapchainKHR", dev, gput(&swci, sizeof swci), 0, gsw)), VK_SUCCESS);
        uint64_t failed_swap = g64(gsw);
        CHECK_EQ(VKR(G("vkResetFences", dev, 1, gput(&fence, 8))), VK_SUCCESS);
        CHECK_EQ(VKR(G("vkAcquireNextImageKHR", dev, failed_swap, UINT64_MAX, 0, fence, gidx)), VK_SUCCESS);
        CHECK_EQ(VKR(G("vkWaitForFences", dev, 1, gput(&fence, 8), VK_TRUE, UINT64_MAX)), VK_SUCCESS);
        uint64_t swaps[2] = { failed_swap, sw };
        uint32_t indices[2] = { g32(gidx), idx };
        uint64_t results = galloc(2 * sizeof(VkResult));
        pi.swapchainCount = 2;
        pi.pSwapchains = GP(gput(swaps, sizeof swaps));
        pi.pImageIndices = GP(gput(indices, sizeof indices));
        pi.pResults = GP(results);
        vkf_obj *o = vkf_obj_of(dev, VKG_KIND_VkDevice);
        g_present_real_create_pool = VKF_FN(o->fns, vkCreateCommandPool);
        o->fns->f[VKG_vkCreateCommandPool] = (void (*)(void))fail_first_present_pool;
        g_present_create_pool_attempts = 0;
        int32_t r = VKR(G("vkQueuePresentKHR", queue, gput(&pi, sizeof pi)));
        o->fns->f[VKG_vkCreateCommandPool] = (void (*)(void))g_present_real_create_pool;
        CHECK_EQ(g_present_create_pool_attempts, 2);
        CHECK_EQ(r, VK_ERROR_OUT_OF_HOST_MEMORY);
        CHECK_EQ((int32_t)g32(results), VK_ERROR_OUT_OF_HOST_MEMORY);
        CHECK_EQ((int32_t)g32(results + 4), VK_SUCCESS);
        CHECK_EQ(VKR(G("vkQueueWaitIdle", queue)), VK_SUCCESS);
        G("vkDestroySwapchainKHR", dev, failed_swap, 0);
        G("vkDestroySurfaceKHR", g_inst, failed_surface, 0);
    } else {
        char cap[512];
        const char *tmp = getenv("TMPDIR");
        snprintf(cap, sizeof cap, "%s/relift-vk-capture-nh-%d", tmp && *tmp ? tmp : "/tmp", (int)getpid());
        uint64_t frames = vi_guest_frames();
        char shot[600];
        snprintf(shot, sizeof shot, "%s-window.png", cap);
        rl_vk_capture(cap);
        rl_vk_window_shot(shot);
        CHECK(rl_vk_window_shot_pending());
        CHECK_EQ(VKR(G("vkQueuePresentKHR", queue, gput(&pi, sizeof pi))), VK_SUCCESS);
        rl_vk_capture(NULL);
        CHECK_EQ(vi_guest_frames(), frames + 1);
        CHECK(capture_is_the_clear_color(cap, VK_FORMAT_R8G8B8A8_UNORM));
        CHECK(!rl_vk_window_shot_pending());
        CHECK(png_is_the_clear_color(shot, VK_FORMAT_R8G8B8A8_UNORM));
        uint32_t hw = 0, hh = 0, made = 0;
        CHECK(rl_vk_swapchain_host(sw, &hw, &hh, &made));
        CHECK_EQ(hw, 64);
        t_note("  %s: presented offscreen without VK_EXT_headless_surface\n", name);
    }
    CHECK_EQ(VKR(G("vkDeviceWaitIdle", dev)), VK_SUCCESS);
    for (uint32_t i = 0; i < nwait; i++)
        G("vkDestroySemaphore", dev, (uintptr_t)waits[i], 0);
    CHECK_EQ(g_present_wait_count, nwait);
    CHECK(g_present_last_wait == waits[nwait - 1]);
    CHECK_EQ(g_present_last_stage, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    G("vkDestroyCommandPool", dev, g64(gpool), 0);
    G("vkDestroyFence", dev, fence, 0);
    G("vkDestroySwapchainKHR", dev, sw, 0);
    G("vkDestroyDevice", dev, 0);
    G("vkDestroySurfaceKHR", g_inst, surface, 0);
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(g_host_surface_calls, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
}

TEST(vk_vi_surface_works_offscreen_without_headless_surface)
{
    check_offscreen_present(false);
}

TEST(vk_present_second_swapchain_keeps_waits_after_first_pool_failure)
{
    check_offscreen_present(true);
}

static int32_t create_device(uint64_t pd, uint64_t features, uint64_t *dev)
{
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueCount = 1,
        .pQueuePriorities = GP(gput(&prio, 4)),
    };
    VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = GP(gput(&qci, sizeof qci)),
        .pEnabledFeatures = GP(features),
    };
    uint64_t out = galloc(8);
    rl_st64(g_mem, out, 0);
    int32_t r = VKR(G("vkCreateDevice", pd, gput(&dci, sizeof dci), 0, out));
    *dev = g64(out);
    return r;
}

static void finish(uint64_t dev)
{
    if (dev)
        G("vkDestroyDevice", dev, 0);
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
    g_tweak = NULL;
    g_drop_feature = -1;
}

static VkPhysicalDeviceLimits guest_limits(uint64_t pd)
{
    uint64_t gp = galloc(sizeof(VkPhysicalDeviceProperties));
    G("vkGetPhysicalDeviceProperties", pd, gp);
    VkPhysicalDeviceLimits l;
    memcpy(&l, g_mem + gp + offsetof(VkPhysicalDeviceProperties, limits), sizeof l);
    return l;
}

static bool limits_are_the_switch(const VkPhysicalDeviceLimits *l)
{
    VkPhysicalDeviceLimits a = *l, b = vkf_switch.props.limits;
    a.timestampPeriod = b.timestampPeriod = 0;
    return !memcmp(&a, &b, sizeof a);
}

TEST(vk_memory_types_are_ones_buffers_and_images_may_use)
{
    VkPhysicalDeviceMemoryProperties h = { .memoryTypeCount = 7, .memoryHeapCount = 1 };
    h.memoryHeaps[0] = (VkMemoryHeap){ .size = 8ull << 30, .flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT };
    const uint32_t dl = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    const uint32_t coh = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, cached = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    const uint32_t flags[7] = { dl, dl, dl, dl | hv | cached, dl | hv | coh, dl | hv | coh | cached, dl | hv | coh | cached };
    for (uint32_t t = 0; t < 7; t++)
        h.memoryTypes[t] = (VkMemoryType){ .propertyFlags = flags[t], .heapIndex = 0 };
    const VkPhysicalDeviceMemoryProperties *s = &vkf_switch.memory;
    uint8_t any[VK_MAX_MEMORY_TYPES], used[VK_MAX_MEMORY_TYPES];
    vkf_mem_pick(&h, s, ~0u, ~0u, any);
    vkf_mem_pick(&h, s, 0x41u, 0x1u, used);
    vkf_dev d;
    memset(&d, 0, sizeof d);
    memcpy(d.host_type, used, sizeof used);
    for (uint32_t i = 0; i < s->memoryTypeCount; i++) {
        uint32_t want = s->memoryTypes[i].propertyFlags & (hv | coh | cached);
        CHECK_EQ(h.memoryTypes[used[i]].propertyFlags & want, want);
        CHECK(0x41u & (1u << used[i]));
        if (s->memoryTypes[i].propertyFlags & hv)
            CHECK_EQ(used[i], 6);
        else
            CHECK_EQ(used[i], 0);
    }
    bool moved = false;
    for (uint32_t i = 0; i < s->memoryTypeCount; i++)
        moved = moved || any[i] != used[i];
    CHECK(moved);
    CHECK_EQ(vkf_guest_type_bits(&d, 0x41u), (1u << s->memoryTypeCount) - 1u);
    uint32_t local = 0;
    for (uint32_t i = 0; i < s->memoryTypeCount; i++)
        if (!(s->memoryTypes[i].propertyFlags & hv))
            local |= 1u << i;
    CHECK_EQ(vkf_guest_type_bits(&d, 0x1u), local);
}

/** @brief The device of the queue tests, and whether its fake vkDeviceWaitIdle ran while a queue operation was open. */
static vkf_dev g_idle_dev;
static volatile int g_in_queue_op, g_idle_during_op, g_idle_calls;

static VkResult VKAPI_PTR idle_fake(VkDevice dev)
{
    (void)dev;
    g_idle_during_op |= g_in_queue_op;
    g_idle_calls++;
    return VK_SUCCESS;
}

/** @brief Opens a queue operation on another thread, holds it 50 ms, and closes it. */
static void *queue_op(void *arg)
{
    vkf_call *k = arg;
    vkf_queue_lock(k);
    g_in_queue_op = 1;
    struct timespec ts = { 0, 50 * 1000 * 1000 };
    nanosleep(&ts, NULL);
    g_in_queue_op = 0;
    vkf_queue_unlock(k);
    return NULL;
}

TEST(vk_waiting_for_the_device_holds_every_queue)
{
    static vkf_fns fns;
    fns.f[VKG_vkDeviceWaitIdle] = (void (*)(void))idle_fake;
    static vkf_obj obj;
    obj.dev = &g_idle_dev;
    for (uint32_t shared = 0; shared < 2; shared++) {
        memset(&g_idle_dev, 0, sizeof g_idle_dev);
        pthread_mutex_init(&g_idle_dev.queue_lock, NULL);
        pthread_rwlock_init(&g_idle_dev.idle_lock, NULL);
        g_idle_dev.guest_queues = 2;
        g_idle_dev.host_queues = shared ? 1 : 2;
        vkf_call k;
        memset(&k, 0, sizeof k);
        k.obj = &obj;
        g_idle_during_op = 0;
        g_idle_calls = 0;
        pthread_t th;
        CHECK_EQ(pthread_create(&th, NULL, queue_op, &k), 0);
        while (!g_in_queue_op) {
            struct timespec ts = { 0, 1000 * 1000 };
            nanosleep(&ts, NULL);
        }
        vkf_device_wait_idle(&g_idle_dev, &fns, NULL);
        pthread_join(th, NULL);
        CHECK(!g_idle_during_op);
        vkf_queue_lock(&k);
        vkf_device_wait_idle(&g_idle_dev, &fns, NULL);
        vkf_queue_unlock(&k);
        CHECK_EQ(g_idle_calls, 2);
        pthread_rwlock_destroy(&g_idle_dev.idle_lock);
        pthread_mutex_destroy(&g_idle_dev.queue_lock);
    }
}

TEST(vk_a_failing_result_is_logged_once_with_its_caller)
{
    static rl_ctx c;
    c.x[30] = 0x8123456;
    vkf_call k;
    memset(&k, 0, sizeof k);
    k.c = &c;
    int fds[2];
    fflush(stderr);
    CHECK_EQ(pipe(fds), 0);
    int saved = dup(2);
    dup2(fds[1], 2);
    CHECK_EQ(vkf_result(&k, VKG_vkCreateBuffer, VK_SUCCESS), VK_SUCCESS);
    CHECK_EQ(vkf_result(&k, VKG_vkCreateBuffer, VK_INCOMPLETE), VK_INCOMPLETE);
    CHECK_EQ(vkf_result(&k, VKG_vkCreateBuffer, VK_ERROR_FEATURE_NOT_PRESENT), VK_ERROR_FEATURE_NOT_PRESENT);
    CHECK_EQ(vkf_result(&k, VKG_vkCreateBuffer, VK_ERROR_FEATURE_NOT_PRESENT), VK_ERROR_FEATURE_NOT_PRESENT);
    CHECK_EQ(vkf_result(&k, VKG_vkCreateImage, VK_ERROR_FEATURE_NOT_PRESENT), VK_ERROR_FEATURE_NOT_PRESENT);
    fflush(stderr);
    dup2(saved, 2);
    close(saved);
    close(fds[1]);
    static char out[4096];
    ssize_t got = read(fds[0], out, sizeof out - 1);
    out[got > 0 ? got : 0] = 0;
    close(fds[0]);
    const char *one = "vkCreateBuffer: VK_ERROR_FEATURE_NOT_PRESENT (-8), called from 0x8123456";
    const char *at = strstr(out, one);
    CHECK(at != NULL);
    CHECK(at && !strstr(at + 1, one));
    CHECK(strstr(out, "vkCreateImage: VK_ERROR_FEATURE_NOT_PRESENT (-8)") != NULL);
    CHECK(!strstr(out, "VK_INCOMPLETE") && !strstr(out, "(5)"));
}

TEST(vk_guest_sees_the_switch_driver)
{
    uint64_t pd = boot_fake(NULL, -1);
    CHECK(pd != 0);
    uint64_t gp = galloc(sizeof(VkPhysicalDeviceProperties));
    G("vkGetPhysicalDeviceProperties", pd, gp);
    VkPhysicalDeviceProperties p;
    memcpy(&p, g_mem + gp, sizeof p);
    CHECK(!strcmp(p.deviceName, vkf_switch.props.deviceName));
    CHECK_EQ(p.apiVersion, vkf_switch.props.apiVersion);
    CHECK_EQ(p.driverVersion, vkf_switch.props.driverVersion);
    CHECK_EQ(p.vendorID, vkf_switch.props.vendorID);
    CHECK_EQ(p.deviceID, vkf_switch.props.deviceID);
    CHECK(limits_are_the_switch(&p.limits));
    uint64_t chain = 0;
    for (uint32_t i = vkf_switch.props_ext_count; i-- > 0;) {
        uint64_t g = galloc(vkf_switch.props_ext[i].size);
        rl_st32(g_mem, g, (uint32_t)vkf_switch.props_ext[i].stype);
        rl_st64(g_mem, g + 8, chain);
        chain = g;
    }
    VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = GP(chain) };
    uint64_t g2 = gput(&p2, sizeof p2);
    G("vkGetPhysicalDeviceProperties2", pd, g2);
    CHECK(!memcmp(g_mem + g2 + offsetof(VkPhysicalDeviceProperties2, properties), &p, sizeof p));
    uint64_t g = chain;
    for (uint32_t i = 0; i < vkf_switch.props_ext_count; i++, g = g64(g + 8)) {
        const vkf_switch_struct *s = &vkf_switch.props_ext[i];
        CHECK(!memcmp(g_mem + g + 16, (const uint8_t *)s->data + 16, s->size - 16));
    }
    uint64_t gm = galloc(sizeof(VkPhysicalDeviceMemoryProperties));
    G("vkGetPhysicalDeviceMemoryProperties", pd, gm);
    CHECK(!memcmp(g_mem + gm, &vkf_switch.memory, sizeof vkf_switch.memory));
    uint64_t gf = galloc(sizeof(VkPhysicalDeviceFeatures));
    G("vkGetPhysicalDeviceFeatures", pd, gf);
    const VkBool32 *gb = (const VkBool32 *)(g_mem + gf), *sb = (const VkBool32 *)&vkf_switch.features;
    for (unsigned i = 0; i < sizeof(VkPhysicalDeviceFeatures) / sizeof(VkBool32); i++)
        CHECK(!gb[i] || sb[i]);
    uint64_t gn = galloc(4);
    CHECK_EQ(VKR(G("vkEnumerateDeviceExtensionProperties", pd, 0, gn, 0)), VK_SUCCESS);
    uint32_t n = g32(gn);
    uint64_t ge = galloc(n * sizeof(VkExtensionProperties));
    CHECK_EQ(VKR(G("vkEnumerateDeviceExtensionProperties", pd, 0, gn, ge)), VK_SUCCESS);
    for (uint32_t i = 0; i < n; i++) {
        const VkExtensionProperties *e = (const VkExtensionProperties *)(g_mem + ge) + i;
        const VkExtensionProperties *s = vkf_switch_ext(vkf_switch.device_exts, vkf_switch.device_ext_count, e->extensionName);
        CHECK(s != NULL);
        CHECK_EQ(e->specVersion, s->specVersion);
    }
    uint64_t gfp = galloc(sizeof(VkFormatProperties));
    for (uint32_t f = 0; f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK; f++) {
        G("vkGetPhysicalDeviceFormatProperties", pd, f, gfp);
        VkFormatProperties s = vkf_switch_format_props((VkFormat)f);
        CHECK_EQ(g32(gfp) & ~s.linearTilingFeatures, 0);
        CHECK_EQ(g32(gfp + 4) & ~s.optimalTilingFeatures, 0);
        CHECK_EQ(g32(gfp + 8) & ~s.bufferFeatures, 0);
    }
    uint64_t gv = galloc(4);
    CHECK_EQ(VKR(G("vkEnumerateInstanceVersion", gv)), VK_SUCCESS);
    CHECK_EQ(g32(gv), vkf_switch.instance_version);
    uint64_t dev;
    CHECK_EQ(create_device(pd, 0, &dev), VK_SUCCESS);
    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = 4096,
        .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
    };
    uint64_t gbuf = galloc(8);
    CHECK_EQ(VKR(G("vkCreateBuffer", dev, gput(&bci, sizeof bci), 0, gbuf)), VK_SUCCESS);
    uint64_t greq = galloc(sizeof(VkMemoryRequirements));
    G("vkGetBufferMemoryRequirements", dev, g64(gbuf), greq);
    uint32_t bits = g32(greq + offsetof(VkMemoryRequirements, memoryTypeBits));
    CHECK(bits != 0);
    CHECK_EQ(bits >> vkf_switch.memory.memoryTypeCount, 0);
    uint32_t type = memory_type(pd, bits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    CHECK(type != UINT32_MAX);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = 4096, .memoryTypeIndex = type };
    uint64_t gmem = galloc(8);
    CHECK_EQ(VKR(G("vkAllocateMemory", dev, gput(&ai, sizeof ai), 0, gmem)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkBindBufferMemory", dev, g64(gbuf), g64(gmem), 0)), VK_SUCCESS);
    G("vkDestroyBuffer", dev, g64(gbuf), 0);
    G("vkFreeMemory", dev, g64(gmem), 0);
    finish(dev);
}

/** @brief The guest's vkGetPhysicalDeviceFeatures. */
static VkPhysicalDeviceFeatures guest_features(uint64_t pd)
{
    uint64_t gf = galloc(sizeof(VkPhysicalDeviceFeatures));
    G("vkGetPhysicalDeviceFeatures", pd, gf);
    VkPhysicalDeviceFeatures f;
    memcpy(&f, g_mem + gf, sizeof f);
    return f;
}

TEST(vk_a_device_on_the_cores_shows_the_guest_what_its_own_shows)
{
    CHECK_EQ(boot(NULL), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pd = 0;
    CHECK_EQ(physical_devices(&pd, 1), 1);
    VkPhysicalDeviceFeatures before = guest_features(pd);
    const VkBool32 *b = (const VkBool32 *)&before, *sw = (const VkBool32 *)&vkf_switch.features;
    for (unsigned i = 0; i < sizeof before / sizeof(VkBool32); i++)
        CHECK(!b[i] || sw[i]);
    uint64_t dev;
    CHECK_EQ(create_device(pd, 0, &dev), VK_SUCCESS);
    CHECK_EQ(rl_vk_device_shared(dev), 1);
    VkPhysicalDeviceFeatures shared = guest_features(pd);
    CHECK(!memcmp(&shared, &before, sizeof before));
    G("vkDestroyDevice", dev, 0);
    if (before.robustBufferAccess) {
        VkPhysicalDeviceFeatures robust = { .robustBufferAccess = VK_TRUE };
        CHECK_EQ(create_device(pd, gput(&robust, sizeof robust), &dev), VK_SUCCESS);
        /* The NVN layer keeps robustBufferAccess on the core's device when the host allows it (39aa963d6): then a
         * guest asking for it is served by the shared device; otherwise it gets its own. Either way it sees the same
         * features. */
        int shared_robust = rl_vk_device_shared(dev);
        CHECK(shared_robust == 0 || shared_robust == 1);
        VkPhysicalDeviceFeatures own = guest_features(pd);
        CHECK(!memcmp(&own, &before, sizeof before));
        G("vkDestroyDevice", dev, 0);
    }
    CHECK_EQ(create_device(pd, 0, &dev), VK_SUCCESS);
    CHECK_EQ(rl_vk_device_shared(dev), 1);
    finish(dev);
}

static void large_host(VkPhysicalDeviceLimits *l)
{
    l->maxBoundDescriptorSets = 64;
    l->maxPerStageDescriptorSamplers = 1u << 20;
    l->maxPushConstantsSize = 1024;
    l->maxImageDimension2D = 1u << 16;
    l->maxVertexInputAttributes = 64;
    l->minUniformBufferOffsetAlignment = 1;
}

TEST(vk_a_larger_host_shows_the_switch_limits)
{
    uint64_t pd = boot_fake(large_host, -1);
    CHECK(pd != 0);
    VkPhysicalDeviceLimits l = guest_limits(pd);
    CHECK(limits_are_the_switch(&l));
    uint64_t dev;
    CHECK_EQ(create_device(pd, 0, &dev), VK_SUCCESS);
    finish(dev);
}

static void small_descriptors(VkPhysicalDeviceLimits *l)
{
    l->maxBoundDescriptorSets = 2;
    l->maxPerStageDescriptorSamplers = 3;
    l->maxPushConstantsSize = 64;
}

static uint64_t ubo_pool(uint64_t dev, VkDescriptorPoolCreateFlags flags)
{
    VkDescriptorPoolSize size = { .type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .descriptorCount = 4 };
    VkDescriptorPoolCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .flags = flags,
        .maxSets = 4,
        .poolSizeCount = 1,
        .pPoolSizes = GP(gput(&size, sizeof size)),
    };
    uint64_t out = galloc(8);
    rl_st64(g_mem, out, 0);
    return VKR(G("vkCreateDescriptorPool", dev, gput(&ci, sizeof ci), 0, out)) == VK_SUCCESS ? g64(out) : 0;
}

static uint64_t ubo_sets(uint64_t dev, uint64_t pool, uint64_t layout, uint32_t n)
{
    uint64_t layouts = galloc(8u * n), sets = galloc(8u * n);
    for (uint32_t i = 0; i < n; i++) {
        rl_st64(g_mem, layouts + 8u * i, layout);
        rl_st64(g_mem, sets + 8u * i, 0);
    }
    VkDescriptorSetAllocateInfo ai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = (VkDescriptorPool)(uintptr_t)pool,
        .descriptorSetCount = n,
        .pSetLayouts = GP(layouts),
    };
    if (VKR(G("vkAllocateDescriptorSets", dev, gput(&ai, sizeof ai), sets)) != VK_SUCCESS)
        return 0;
    for (uint32_t i = 0; i < n; i++)
        if (!g64(sets + 8u * i))
            return 0;
    return sets;
}

TEST(vk_descriptor_pools_hold_more_than_their_counts)
{
    CHECK_EQ(boot(NULL), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pds[8];
    CHECK(physical_devices(pds, 8) > 0);
    uint64_t dev = make_device(pds[0], queue_family(pds[0], 0), NULL, 0);
    CHECK(dev != 0);
    VkDescriptorSetLayoutBinding b = {
        .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
        .descriptorCount = 1,
        .stageFlags = VK_SHADER_STAGE_ALL,
    };
    VkDescriptorSetLayoutCreateInfo lci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = GP(gput(&b, sizeof b)),
    };
    uint64_t gl = galloc(8);
    CHECK_EQ(VKR(G("vkCreateDescriptorSetLayout", dev, gput(&lci, sizeof lci), 0, gl)), VK_SUCCESS);
    uint64_t layout = g64(gl);
    uint64_t pool = ubo_pool(dev, 0);
    CHECK(pool != 0);
    CHECK(ubo_sets(dev, pool, layout, 3) != 0);
    CHECK(ubo_sets(dev, pool, layout, 64) != 0);
    CHECK(ubo_sets(dev, pool, layout, 2) != 0);
    CHECK_EQ(VKR(G("vkResetDescriptorPool", dev, pool, 0)), VK_SUCCESS);
    CHECK(ubo_sets(dev, pool, layout, 40) != 0);
    G("vkDestroyDescriptorPool", dev, pool, 0);
    uint64_t fpool = ubo_pool(dev, VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT);
    CHECK(fpool != 0);
    uint64_t sets = ubo_sets(dev, fpool, layout, 20);
    CHECK(sets != 0);
    CHECK_EQ(VKR(G("vkFreeDescriptorSets", dev, fpool, 20, sets)), VK_SUCCESS);
    sets = ubo_sets(dev, fpool, layout, 20);
    CHECK(sets != 0);
    CHECK_EQ(VKR(G("vkFreeDescriptorSets", dev, fpool, 1, sets + 8u * 19)), VK_SUCCESS);
    G("vkDestroyDescriptorPool", dev, fpool, 0);
    CHECK(ubo_sets(dev, ubo_pool(dev, 0), layout, 9) != 0);
    G("vkDestroyDescriptorSetLayout", dev, layout, 0);
    G("vkDestroyDevice", dev, 0);
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
}

static int32_t set_layout(uint64_t dev, uint32_t samplers, uint64_t *out)
{
    VkDescriptorSetLayoutBinding b = {
        .binding = 0,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = samplers,
        .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
    };
    VkDescriptorSetLayoutCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = GP(gput(&b, sizeof b)),
    };
    uint64_t g = galloc(8);
    rl_st64(g_mem, g, 0);
    int32_t r = VKR(G("vkCreateDescriptorSetLayout", dev, gput(&ci, sizeof ci), 0, g));
    *out = g64(g);
    return r;
}

static int32_t pipeline_layout(uint64_t dev, const uint64_t *sets, uint32_t n, uint32_t push)
{
    VkPushConstantRange pr = { .stageFlags = VK_SHADER_STAGE_VERTEX_BIT, .size = push };
    VkPipelineLayoutCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = n,
        .pSetLayouts = GP(gput(sets, 8ull * n)),
        .pushConstantRangeCount = push ? 1 : 0,
        .pPushConstantRanges = GP(gput(&pr, sizeof pr)),
    };
    uint64_t g = galloc(8);
    rl_st64(g_mem, g, 0);
    int32_t r = VKR(G("vkCreatePipelineLayout", dev, gput(&ci, sizeof ci), 0, g));
    if (r == VK_SUCCESS)
        G("vkDestroyPipelineLayout", dev, g64(g), 0);
    return r;
}

TEST(vk_a_smaller_host_fails_only_the_calls_past_its_limits)
{
    const VkPhysicalDeviceLimits *s = &vkf_switch.props.limits;
    CHECK(s->maxBoundDescriptorSets > 2 && s->maxPushConstantsSize > 64);
    uint64_t pd = boot_fake(small_descriptors, -1);
    CHECK(pd != 0);
    VkPhysicalDeviceLimits l = guest_limits(pd);
    CHECK(limits_are_the_switch(&l));
    uint64_t dev;
    CHECK_EQ(create_device(pd, 0, &dev), VK_SUCCESS);
    uint64_t small;
    CHECK_EQ(set_layout(dev, 2, &small), VK_SUCCESS);
    uint64_t sets[3] = { small, small, small };
    CHECK_EQ(pipeline_layout(dev, sets, 1, 64), VK_SUCCESS);
    CHECK_EQ(pipeline_layout(dev, sets, 1, 128), VK_ERROR_INITIALIZATION_FAILED);
    CHECK_EQ(pipeline_layout(dev, sets, 3, 0), VK_ERROR_INITIALIZATION_FAILED);
    G("vkDestroyDescriptorSetLayout", dev, small, 0);
    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .extent = { l.maxImageDimension2D * 2, 1, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT,
    };
    uint64_t gi = galloc(8);
    CHECK(VKR(G("vkCreateImage", dev, gput(&ici, sizeof ici), 0, gi)) < 0);
    VkFramebufferCreateInfo fci = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .width = l.maxFramebufferWidth * 2,
        .height = 1,
        .layers = 1,
    };
    uint64_t gf = galloc(8);
    CHECK(VKR(G("vkCreateFramebuffer", dev, gput(&fci, sizeof fci), 0, gf)) < 0);
    finish(dev);
}

TEST(vk_a_smaller_host_forwards_descriptor_counts_past_its_limits)
{
    CHECK(vkf_switch.props.limits.maxPerStageDescriptorSamplers > 3);
    uint64_t pd = boot_fake(small_descriptors, -1);
    CHECK(pd != 0);
    uint64_t dev;
    CHECK_EQ(create_device(pd, 0, &dev), VK_SUCCESS);
    uint64_t big, small;
    CHECK_EQ(set_layout(dev, 4, &big), VK_SUCCESS);
    CHECK(big != 0);
    CHECK_EQ(set_layout(dev, 2, &small), VK_SUCCESS);
    uint64_t two[2] = { small, small };
    CHECK_EQ(pipeline_layout(dev, two, 2, 0), VK_SUCCESS);
    rl_cfg()->strict = true;
    uint64_t refused;
    CHECK_EQ(set_layout(dev, 4, &refused), VK_ERROR_INITIALIZATION_FAILED);
    CHECK_EQ(refused, 0);
    CHECK_EQ(pipeline_layout(dev, two, 2, 0), VK_ERROR_INITIALIZATION_FAILED);
    uint64_t one;
    CHECK_EQ(set_layout(dev, 1, &one), VK_SUCCESS);
    uint64_t fits[2] = { one, small };
    CHECK_EQ(pipeline_layout(dev, fits, 2, 0), VK_SUCCESS);
    rl_cfg()->strict = false;
    G("vkDestroyDescriptorSetLayout", dev, one, 0);
    G("vkDestroyDescriptorSetLayout", dev, small, 0);
    G("vkDestroyDescriptorSetLayout", dev, big, 0);
    finish(dev);
}

static void few_attributes(VkPhysicalDeviceLimits *l) { l->maxVertexInputAttributes = vkf_switch.props.limits.maxVertexInputAttributes - 1; }

TEST(vk_a_host_short_of_an_unchecked_limit_shows_its_own)
{
    uint64_t pd = boot_fake(few_attributes, -1);
    CHECK(pd != 0);
    VkPhysicalDeviceLimits l = guest_limits(pd);
    CHECK_EQ(l.maxVertexInputAttributes, vkf_switch.props.limits.maxVertexInputAttributes - 1);
    l.maxVertexInputAttributes = vkf_switch.props.limits.maxVertexInputAttributes;
    CHECK(limits_are_the_switch(&l));
    uint64_t dev;
    CHECK_EQ(create_device(pd, 0, &dev), VK_SUCCESS);
    G("vkDestroyDevice", dev, 0);
    rl_cfg()->strict = true;
    CHECK_EQ(create_device(pd, 0, &dev), VK_ERROR_INITIALIZATION_FAILED);
    rl_cfg()->strict = false;
    CHECK_EQ(dev, 0);
    finish(0);
}

TEST(vk_a_feature_the_host_lacks_is_hidden_and_refused)
{
    const VkBool32 *sb = (const VkBool32 *)&vkf_switch.features;
    int pick = -1;
    for (int i = 0; i < (int)(sizeof(VkPhysicalDeviceFeatures) / sizeof(VkBool32)) && pick < 0; i++)
        if (sb[i])
            pick = i;
    CHECK(pick >= 0);
    uint64_t pd = boot_fake(NULL, pick);
    CHECK(pd != 0);
    uint64_t gf = galloc(sizeof(VkPhysicalDeviceFeatures));
    G("vkGetPhysicalDeviceFeatures", pd, gf);
    CHECK_EQ(g32(gf + 4ull * (uint64_t)pick), VK_FALSE);
    VkPhysicalDeviceFeatures2 f2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    uint64_t g2 = gput(&f2, sizeof f2);
    G("vkGetPhysicalDeviceFeatures2", pd, g2);
    CHECK_EQ(g32(g2 + offsetof(VkPhysicalDeviceFeatures2, features) + 4ull * (uint64_t)pick), VK_FALSE);
    VkPhysicalDeviceFeatures want = { 0 };
    ((VkBool32 *)&want)[pick] = VK_TRUE;
    uint64_t dev;
    CHECK_EQ(create_device(pd, gput(&want, sizeof want), &dev), VK_ERROR_FEATURE_NOT_PRESENT);
    finish(0);
}

static void record_fill(uint64_t cb, uint64_t buf, uint32_t value, uint32_t flags)
{
    VkCommandBufferInheritanceInfo inh = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO };
    VkCommandBufferBeginInfo bi = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = flags,
        .pInheritanceInfo = GP(gput(&inh, sizeof inh)),
    };
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    CHECK_EQ(VKR(G("vkBeginCommandBuffer", cb, gput(&bi, sizeof bi))), VK_SUCCESS);
    G("vkCmdFillBuffer", cb, buf, 0, VK_WHOLE_SIZE, value);
    G("vkCmdPipelineBarrier", cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, gput(&mb, sizeof mb), 0, 0, 0, 0);
    CHECK_EQ(VKR(G("vkEndCommandBuffer", cb)), VK_SUCCESS);
}

static uint32_t submit_and_read(uint64_t dev, uint64_t queue, uint64_t cb, uint64_t fence, const mapped_buf *b, bool two)
{
    uint64_t gfence = gput(&fence, 8);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = GP(gput(&cb, 8)) };
    VkCommandBufferSubmitInfo ci = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = (VkCommandBuffer)GP(cb) };
    VkSubmitInfo2 si2 = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = GP(gput(&ci, sizeof ci)) };
    VkResult r = two ? VKR(G("vkQueueSubmit2", queue, 1, gput(&si2, sizeof si2), fence))
                     : VKR(G("vkQueueSubmit", queue, 1, gput(&si, sizeof si), fence));
    if (r != VK_SUCCESS || VKR(G("vkWaitForFences", dev, 1, gfence, VK_TRUE, UINT64_MAX)) != VK_SUCCESS ||
        VKR(G("vkResetFences", dev, 1, gfence)) != VK_SUCCESS)
        return 0;
    return g32(b->ptr + 60);
}

TEST(vk_secondary_command_buffers_submit_through_a_primary)
{
    CHECK_EQ(boot(NULL), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pds[8];
    CHECK(physical_devices(pds, 8) > 0);
    uint64_t dev = make_device(pds[0], queue_family(pds[0], 0), NULL, 0);
    CHECK(dev != 0);
    uint64_t gq = galloc(8);
    G("vkGetDeviceQueue", dev, 0, 0, gq);
    uint64_t queue = g64(gq);
    mapped_buf b;
    CHECK_EQ(make_mapped(pds[0], dev, 64, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &b), 0);
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    uint64_t gpool = galloc(8);
    CHECK_EQ(VKR(G("vkCreateCommandPool", dev, gput(&pci, sizeof pci), 0, gpool)), VK_SUCCESS);
    VkCommandBufferAllocateInfo cai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = (VkCommandPool)GP(g64(gpool)),
        .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY,
        .commandBufferCount = 2,
    };
    uint64_t gcb = galloc(16);
    CHECK_EQ(VKR(G("vkAllocateCommandBuffers", dev, gput(&cai, sizeof cai), gcb)), VK_SUCCESS);
    uint64_t cb = g64(gcb), cb2 = g64(gcb + 8);
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    uint64_t gf = galloc(8);
    CHECK_EQ(VKR(G("vkCreateFence", dev, gput(&fci, sizeof fci), 0, gf)), VK_SUCCESS);
    uint64_t fence = g64(gf);
    record_fill(cb, b.buf, 0x01020304u, VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT);
    CHECK_EQ(submit_and_read(dev, queue, cb, fence, &b, false), 0x01020304u);
    memset(g_mem + b.ptr, 0, 64);
    CHECK_EQ(submit_and_read(dev, queue, cb, fence, &b, true), 0x01020304u);
    record_fill(cb, b.buf, 0x0A0B0C0Du, 0);
    CHECK_EQ(submit_and_read(dev, queue, cb, fence, &b, false), 0x0A0B0C0Du);
    record_fill(cb2, b.buf, 0x11111111u, 0);
    CHECK_EQ(submit_and_read(dev, queue, cb2, fence, &b, true), 0x11111111u);
    G("vkFreeCommandBuffers", dev, g64(gpool), 1, gcb);
    CHECK_EQ(VKR(G("vkAllocateCommandBuffers", dev, gput(&cai, sizeof cai), gcb)), VK_SUCCESS);
    record_fill(g64(gcb), b.buf, 0x22222222u, 0);
    CHECK_EQ(submit_and_read(dev, queue, g64(gcb), fence, &b, false), 0x22222222u);
    G("vkDestroyFence", dev, fence, 0);
    G("vkDestroyCommandPool", dev, g64(gpool), 0);
    G("vkDestroyBuffer", dev, b.buf, 0);
    G("vkFreeMemory", dev, b.mem, 0);
    G("vkDestroyDevice", dev, 0);
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
}

static void *(*g_idle_real_gdpa)(void *, const char *);
static PFN_vkDeviceWaitIdle g_real_idle;
static PFN_vkFreeCommandBuffers g_real_free_cbs;
static PFN_vkGetFenceStatus g_real_fence_status;
static PFN_vkDestroyCommandPool g_real_destroy_pool;
static PFN_vkAllocateMemory g_real_alloc;
static unsigned g_idles, g_freed, g_freed_early, g_pools_destroyed, g_pools_destroyed_early;
static VkFence g_watch;
static VkDeviceSize g_last_alloc;

static VkResult VKAPI_PTR noting_alloc(VkDevice dev, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *cb, VkDeviceMemory *out)
{
    g_last_alloc = ai->allocationSize;
    return g_real_alloc(dev, ai, cb, out);
}

static VkResult VKAPI_PTR counting_idle(VkDevice dev)
{
    g_idles++;
    return g_real_idle(dev);
}

static void VKAPI_PTR counting_free_cbs(VkDevice dev, VkCommandPool pool, uint32_t n, const VkCommandBuffer *cbs)
{
    for (uint32_t i = 0; i < n; i++)
        if (cbs[i]) {
            g_freed++;
            if (g_watch && g_real_fence_status(dev, g_watch) != VK_SUCCESS)
                g_freed_early++;
        }
    g_real_free_cbs(dev, pool, n, cbs);
}

static void VKAPI_PTR counting_destroy_pool(VkDevice dev, VkCommandPool pool, const VkAllocationCallbacks *a)
{
    if (pool) {
        g_pools_destroyed++;
        if (g_watch && g_real_fence_status(dev, g_watch) != VK_SUCCESS)
            g_pools_destroyed_early++;
    }
    g_real_destroy_pool(dev, pool, a);
}

static void *counting_gdpa(void *dev, const char *name)
{
    void *r = g_idle_real_gdpa(dev, name);
    void (*f)(void) = NULL;
    if (r && !strcmp(name, "vkDeviceWaitIdle"))
        memcpy(&g_real_idle, &r, sizeof r), f = (void (*)(void))counting_idle;
    else if (r && !strcmp(name, "vkFreeCommandBuffers"))
        memcpy(&g_real_free_cbs, &r, sizeof r), f = (void (*)(void))counting_free_cbs;
    else if (r && !strcmp(name, "vkDestroyCommandPool"))
        memcpy(&g_real_destroy_pool, &r, sizeof r), f = (void (*)(void))counting_destroy_pool;
    else if (r && !strcmp(name, "vkGetFenceStatus"))
        memcpy(&g_real_fence_status, &r, sizeof r);
    else if (r && !strcmp(name, "vkAllocateMemory"))
        memcpy(&g_real_alloc, &r, sizeof r), f = (void (*)(void))noting_alloc;
    if (f)
        memcpy(&r, &f, sizeof r);
    return r;
}

static void *counting_gipa(void *inst, const char *name)
{
    void *r = g_real_gipa(inst, name);
    if (r && inst && !strcmp(name, "vkGetDeviceProcAddr")) {
        memcpy(&g_idle_real_gdpa, &r, sizeof r);
        void *(*f)(void *, const char *) = counting_gdpa;
        memcpy(&r, &f, sizeof r);
    }
    return r;
}

/** @brief A device, queue, mapped buffer and command pool on a host whose frees and device idles are counted. */
typedef struct free_rig {
    uint64_t dev, queue, pool;
    mapped_buf b;
} free_rig;

static void free_rig_up(free_rig *r)
{
    void *real = rl_hostlib_vulkan_gipa();
    memcpy(&g_real_gipa, &real, sizeof real);
    void *(*fg)(void *, const char *) = counting_gipa;
    void *gipa;
    memcpy(&gipa, &fg, sizeof gipa);
    CHECK_EQ(boot_with(NULL, gipa), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pds[8];
    CHECK(physical_devices(pds, 8) > 0);
    r->dev = make_device(pds[0], queue_family(pds[0], 0), NULL, 0);
    CHECK(r->dev != 0);
    uint64_t gq = galloc(8);
    G("vkGetDeviceQueue", r->dev, 0, 0, gq);
    r->queue = g64(gq);
    CHECK_EQ(make_mapped(pds[0], r->dev, 64, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &r->b), 0);
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    uint64_t gpool = galloc(8);
    CHECK_EQ(VKR(G("vkCreateCommandPool", r->dev, gput(&pci, sizeof pci), 0, gpool)), VK_SUCCESS);
    r->pool = g64(gpool);
    g_idles = g_freed = g_freed_early = g_pools_destroyed = g_pools_destroyed_early = 0;
    g_watch = NULL;
}

static void free_rig_down(free_rig *r)
{
    G("vkDestroyCommandPool", r->dev, r->pool, 0);
    G("vkDestroyBuffer", r->dev, r->b.buf, 0);
    G("vkFreeMemory", r->dev, r->b.mem, 0);
    G("vkDestroyDevice", r->dev, 0);
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
}

/** @brief Allocates a secondary from the rig's pool, records a fill of value, submits it with fence and frees it at once. */
static void submit_and_free(free_rig *r, uint32_t value, uint64_t fence)
{
    VkCommandBufferAllocateInfo cai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = (VkCommandPool)GP(r->pool),
        .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY,
        .commandBufferCount = 1,
    };
    uint64_t gcb = galloc(8);
    CHECK_EQ(VKR(G("vkAllocateCommandBuffers", r->dev, gput(&cai, sizeof cai), gcb)), VK_SUCCESS);
    uint64_t cb = g64(gcb);
    record_fill(cb, r->b.buf, value, 0);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = GP(gput(&cb, 8)) };
    CHECK_EQ(VKR(G("vkQueueSubmit", r->queue, 1, gput(&si, sizeof si), fence)), VK_SUCCESS);
    G("vkFreeCommandBuffers", r->dev, r->pool, 1, gcb);
}

/**
 * @brief In placed mode a mapped allocation reaches the host rounded up to
 * the placed-map alignment: a whole-size placed map of an allocation that is
 * not a multiple of it is invalid (VUID-VkMemoryMapInfo-flags-09651).
 */
TEST(vk_placed_memory_is_allocated_in_whole_placed_pages)
{
    free_rig r;
    free_rig_up(&r);
    vkf_dev *d = vkf_obj_of(r.dev, VKG_KIND_VkDevice)->dev;
    if (!T_NEED_FEATURE("placed Vulkan memory mapping", d->map_mode == RL_VK_MAP_PLACED)) {
        free_rig_down(&r);
        return;
    }
    uint64_t align = d->placed_align ? d->placed_align : 4096;
    t_note("  64-byte buffer memory reached the host as %llu bytes (placed alignment %llu)\n", (unsigned long long)g_last_alloc,
            (unsigned long long)align);
    CHECK(g_last_alloc >= 64);
    CHECK_EQ(g_last_alloc % align, 0);
    CHECK(r.b.ptr != 0);
    free_rig_down(&r);
}

TEST(vk_a_submitted_secondary_freed_at_once_is_freed_when_its_submit_is_done)
{
    free_rig r;
    free_rig_up(&r);
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    uint64_t gf = galloc(8);
    CHECK_EQ(VKR(G("vkCreateFence", r.dev, gput(&fci, sizeof fci), 0, gf)), VK_SUCCESS);
    uint64_t fence = g64(gf);
    g_watch = (VkFence)GP(fence);
    submit_and_free(&r, 0x5A5A5A5Au, fence);
    unsigned at_free = g_freed;
    CHECK_EQ(VKR(G("vkWaitForFences", r.dev, 1, gf, VK_TRUE, UINT64_MAX)), VK_SUCCESS);
    CHECK_EQ(g32(r.b.ptr + 60), 0x5A5A5A5Au);
    CHECK_EQ(VKR(G("vkQueueSubmit", r.queue, 0, 0, 0)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkQueueWaitIdle", r.queue)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkQueueSubmit", r.queue, 0, 0, 0)), VK_SUCCESS);
    t_note("  %u host frees at the guest's free, %u after, %u early, %u device idles\n", at_free, g_freed, g_freed_early,
            g_idles);
    CHECK_EQ(g_idles, 0);
    CHECK_EQ(g_freed_early, 0);
    CHECK_EQ(g_freed, 2);
    g_watch = NULL;
    G("vkDestroyFence", r.dev, fence, 0);
    free_rig_down(&r);
}

TEST(vk_secondaries_freed_every_frame_never_wait_for_the_device)
{
    free_rig r;
    free_rig_up(&r);
    enum { FRAMES = 1000, IN_FLIGHT = 2 };
    uint64_t fences[IN_FLIGHT], gfs[IN_FLIGHT];
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT };
    for (int i = 0; i < IN_FLIGHT; i++) {
        gfs[i] = galloc(8);
        CHECK_EQ(VKR(G("vkCreateFence", r.dev, gput(&fci, sizeof fci), 0, gfs[i])), VK_SUCCESS);
        fences[i] = g64(gfs[i]);
    }
    uint64_t brk = g_brk;
    for (uint32_t f = 0; f < FRAMES; f++) {
        int i = (int)(f % IN_FLIGHT);
        CHECK_EQ(VKR(G("vkWaitForFences", r.dev, 1, gfs[i], VK_TRUE, UINT64_MAX)), VK_SUCCESS);
        CHECK_EQ(VKR(G("vkResetFences", r.dev, 1, gfs[i])), VK_SUCCESS);
        submit_and_free(&r, 0x1000u + f, fences[i]);
        g_brk = brk;
    }
    CHECK_EQ(VKR(G("vkQueueWaitIdle", r.queue)), VK_SUCCESS);
    CHECK_EQ(g32(r.b.ptr + 60), 0x1000u + FRAMES - 1);
    CHECK_EQ(VKR(G("vkQueueSubmit", r.queue, 0, 0, 0)), VK_SUCCESS);
    t_note("  %d frames: %u host frees, %u device idles\n", FRAMES, g_freed, g_idles);
    CHECK_EQ(g_idles, 0);
    CHECK_EQ(g_freed, 2 * FRAMES);
    for (int i = 0; i < IN_FLIGHT; i++)
        G("vkDestroyFence", r.dev, fences[i], 0);
    free_rig_down(&r);
}

static void keep_render_pass(uint64_t dev, bool two, uint64_t *pass)
{
    uint64_t out = galloc(8);
    *pass = 0;
    VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub = {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1,
        .pColorAttachments = GP(gput(&ref, sizeof ref)),
    };
    VkAttachmentDescription a = {
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
    };
    if (!two) {
        VkRenderPassCreateInfo ci = {
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
            .attachmentCount = 1,
            .pAttachments = GP(gput(&a, sizeof a)),
            .subpassCount = 1,
            .pSubpasses = GP(gput(&sub, sizeof sub)),
        };
        uint64_t gci = gput(&ci, sizeof ci);
        uint64_t gatt = (uint64_t)(uintptr_t)ci.pAttachments;
        CHECK_EQ(VKR(G("vkCreateRenderPass", dev, gci, 0, out)), VK_SUCCESS);
        CHECK_EQ(g32(gatt + offsetof(VkAttachmentDescription, loadOp)), VK_ATTACHMENT_LOAD_OP_DONT_CARE);
        *pass = g64(out);
        return;
    }
    VkAttachmentReference2 ref2 = {
        .sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2,
        .attachment = 0,
        .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    };
    VkSubpassDescription2 sub2 = {
        .sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2,
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1,
        .pColorAttachments = GP(gput(&ref2, sizeof ref2)),
    };
    VkAttachmentDescription2 a2 = {
        .sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2,
        .format = a.format,
        .samples = a.samples,
        .loadOp = a.loadOp,
        .storeOp = a.storeOp,
        .stencilLoadOp = a.stencilLoadOp,
        .stencilStoreOp = a.stencilStoreOp,
        .initialLayout = a.initialLayout,
        .finalLayout = a.finalLayout,
    };
    VkRenderPassCreateInfo2 ci2 = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2,
        .attachmentCount = 1,
        .pAttachments = GP(gput(&a2, sizeof a2)),
        .subpassCount = 1,
        .pSubpasses = GP(gput(&sub2, sizeof sub2)),
    };
    CHECK_EQ(VKR(G("vkCreateRenderPass2", dev, gput(&ci2, sizeof ci2), 0, out)), VK_SUCCESS);
    *pass = g64(out);
}

/** @brief Draws half of a known image in a DONT_CARE render pass; *kept is the pixels of the other half that kept their contents. */
static void dont_care_scene(const char *keep, bool two, char *name, uint32_t *kept)
{
    *kept = 0;
    CHECK_EQ(rl_settings_set("vk.keep_attachments", keep), RL_SETTING_OK);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pds[8];
    CHECK(physical_devices(pds, 8) > 0);
    uint64_t pd = pds[0];
    device_name(pd, name);
    uint32_t qf = queue_family(pd, VK_QUEUE_GRAPHICS_BIT);
    uint64_t dev = make_device(pd, qf, NULL, 0);
    CHECK(dev != 0);
    uint64_t gq = galloc(8);
    G("vkGetDeviceQueue", dev, qf, 0, gq);
    uint64_t queue = g64(gq);
    mapped_buf rb;
    CHECK_EQ(make_mapped(pd, dev, W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb), 0);
    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .extent = { W, H, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    uint64_t gi = galloc(8);
    CHECK_EQ(VKR(G("vkCreateImage", dev, gput(&ici, sizeof ici), 0, gi)), VK_SUCCESS);
    uint64_t image = g64(gi);
    uint64_t greq = galloc(sizeof(VkMemoryRequirements));
    G("vkGetImageMemoryRequirements", dev, image, greq);
    VkMemoryRequirements req;
    memcpy(&req, g_mem + greq, sizeof req);
    uint32_t t = memory_type(pd, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = t };
    uint64_t gim = galloc(8);
    CHECK_EQ(VKR(G("vkAllocateMemory", dev, gput(&mai, sizeof mai), 0, gim)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkBindImageMemory", dev, image, g64(gim), 0)), VK_SUCCESS);
    VkImageViewCreateInfo vci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = (VkImage)GP(image),
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    uint64_t gv = galloc(8);
    CHECK_EQ(VKR(G("vkCreateImageView", dev, gput(&vci, sizeof vci), 0, gv)), VK_SUCCESS);
    uint64_t view = g64(gv);
    uint64_t pass;
    keep_render_pass(dev, two, &pass);
    CHECK(pass != 0);
    VkFramebufferCreateInfo fci = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = (VkRenderPass)GP(pass),
        .attachmentCount = 1,
        .pAttachments = GP(gput(&view, 8)),
        .width = W,
        .height = H,
        .layers = 1,
    };
    uint64_t gfb = galloc(8);
    CHECK_EQ(VKR(G("vkCreateFramebuffer", dev, gput(&fci, sizeof fci), 0, gfb)), VK_SUCCESS);
    uint64_t fb = g64(gfb);

    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qf };
    uint64_t gpool = galloc(8);
    CHECK_EQ(VKR(G("vkCreateCommandPool", dev, gput(&pci, sizeof pci), 0, gpool)), VK_SUCCESS);
    VkCommandBufferAllocateInfo cai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = (VkCommandPool)GP(g64(gpool)),
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    uint64_t gcb = galloc(8);
    CHECK_EQ(VKR(G("vkAllocateCommandBuffers", dev, gput(&cai, sizeof cai), gcb)), VK_SUCCESS);
    uint64_t cb = g64(gcb);
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK_EQ(VKR(G("vkBeginCommandBuffer", cb, gput(&bi, sizeof bi))), VK_SUCCESS);
    barrier(cb, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkClearColorValue green = { .float32 = { 0.0f, 1.0f, 0.0f, 1.0f } };
    VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    G("vkCmdClearColorImage", cb, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, gput(&green, sizeof green), 1, gput(&range, sizeof range));
    barrier(cb, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    VkRenderPassBeginInfo rbi = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = (VkRenderPass)GP(pass),
        .framebuffer = (VkFramebuffer)GP(fb),
        .renderArea = { { 0, 0 }, { W, H } },
    };
    G("vkCmdBeginRenderPass", cb, gput(&rbi, sizeof rbi), VK_SUBPASS_CONTENTS_INLINE);
    VkClearAttachment ca = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .clearValue.color.float32 = { 1.0f, 0.0f, 0.0f, 1.0f } };
    VkClearRect rect = { .rect = { { 0, 0 }, { W / 2, H } }, .layerCount = 1 };
    G("vkCmdClearAttachments", cb, 1, gput(&ca, sizeof ca), 1, gput(&rect, sizeof rect));
    G("vkCmdEndRenderPass", cb);
    VkBufferImageCopy bic = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { W, H, 1 } };
    G("vkCmdCopyImageToBuffer", cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.buf, 1, gput(&bic, sizeof bic));
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    G("vkCmdPipelineBarrier", cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, gput(&mb, sizeof mb), 0, 0, 0, 0);
    CHECK_EQ(VKR(G("vkEndCommandBuffer", cb)), VK_SUCCESS);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = GP(gput(&cb, 8)) };
    CHECK_EQ(VKR(G("vkQueueSubmit", queue, 1, gput(&si, sizeof si), 0)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkQueueWaitIdle", queue)), VK_SUCCESS);

    uint32_t drawn = 0, left = 0;
    for (uint32_t y = 0; y < H; y++)
        for (uint32_t x = 0; x < W; x++) {
            uint32_t v = g32(rb.ptr + 4 * (y * W + x));
            if (x < W / 2)
                drawn += v == 0xFF0000FFu;
            else
                left += v == 0xFF00FF00u;
        }
    CHECK_EQ(drawn, W * H / 2);
    G("vkDestroyCommandPool", dev, g64(gpool), 0);
    G("vkDestroyFramebuffer", dev, fb, 0);
    G("vkDestroyRenderPass", dev, pass, 0);
    G("vkDestroyImageView", dev, view, 0);
    G("vkDestroyImage", dev, image, 0);
    G("vkFreeMemory", dev, g64(gim), 0);
    G("vkDestroyBuffer", dev, rb.buf, 0);
    G("vkFreeMemory", dev, rb.mem, 0);
    G("vkDestroyDevice", dev, 0);
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
    *kept = left;
}

TEST(vk_dont_care_attachments_keep_contents)
{
    CHECK_EQ(boot(NULL), 0);
    rl_switch_declare_settings();
    char name[256];
    for (int two = 0; two < 2; two++) {
        uint32_t kept;
        dont_care_scene("off", two, name, &kept);
        t_note("  %s: render pass%s with the guest's DONT_CARE ops kept %u of %u pixels\n", name, two ? "2" : "", kept,
                W * H / 2);
        dont_care_scene("on", two, name, &kept);
        CHECK_EQ(kept, W * H / 2);
        dont_care_scene("auto", two, name, &kept);
        CHECK_EQ(kept, W * H / 2);
    }
    rl_settings_reset();
}

static uint32_t g_seen_bindings[4], g_seen_counts[4], g_seen_flags[4], g_seen_n;
static bool g_seen_sampler;
static PFN_vkCreateDescriptorSetLayout g_real_layout;

static VkResult seen_layout(VkDevice dev, const VkDescriptorSetLayoutCreateInfo *ci,
                            const VkAllocationCallbacks *a, VkDescriptorSetLayout *out)
{
    g_seen_n = ci->bindingCount;
    for (uint32_t i = 0; i < ci->bindingCount && i < 4; i++) {
        g_seen_bindings[i] = ci->pBindings[i].binding;
        g_seen_counts[i] = ci->pBindings[i].descriptorCount;
        if (ci->pBindings[i].pImmutableSamplers)
            g_seen_sampler = ci->pBindings[i].binding == 7 && ci->pBindings[i].pImmutableSamplers[0] != NULL;
    }
    const VkDescriptorSetLayoutBindingFlagsCreateInfo *f = ci->pNext;
    for (uint32_t i = 0; f && i < f->bindingCount && i < 4; i++)
        g_seen_flags[i] = f->pBindingFlags[i];
    VkDescriptorSetLayoutCreateInfo plain = *ci;
    plain.pNext = NULL;
    return g_real_layout(dev, &plain, a, out);
}

TEST(vk_set_layout_bindings_reach_the_host_in_order)
{
    CHECK_EQ(boot(NULL), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pds[8];
    CHECK(physical_devices(pds, 8) > 0);
    uint64_t dev = make_device(pds[0], queue_family(pds[0], 0), NULL, 0);
    CHECK(dev != 0);
    VkSamplerCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .maxLod = 1.0f };
    uint64_t gs = galloc(8);
    CHECK_EQ(VKR(G("vkCreateSampler", dev, gput(&sci, sizeof sci), 0, gs)), VK_SUCCESS);
    uint64_t sampler = g64(gs);
    VkDescriptorSetLayoutBinding b[3] = {
        { .binding = 3, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, .descriptorCount = 1,
          .stageFlags = VK_SHADER_STAGE_ALL },
        { .binding = 8, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, .descriptorCount = 64,
          .stageFlags = VK_SHADER_STAGE_ALL },
        { .binding = 7, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, .descriptorCount = 1,
          .stageFlags = VK_SHADER_STAGE_ALL, .pImmutableSamplers = GP(gput(&sampler, sizeof sampler)) },
    };
    uint64_t gb = gput(b, sizeof b);
    const VkDescriptorBindingFlags flags[3] = { 1, 2, 4 };
    uint64_t gf = gput(flags, sizeof flags);
    VkDescriptorSetLayoutBindingFlagsCreateInfo fci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
        .bindingCount = 3,
        .pBindingFlags = GP(gf),
    };
    VkDescriptorSetLayoutCreateInfo lci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext = GP(gput(&fci, sizeof fci)),
        .bindingCount = 3,
        .pBindings = GP(gb),
    };
    vkf_obj *o = vkf_obj_of(dev, VKG_KIND_VkDevice);
    CHECK(o != NULL);
    g_real_layout = (PFN_vkCreateDescriptorSetLayout)o->fns->f[VKG_vkCreateDescriptorSetLayout];
    o->fns->f[VKG_vkCreateDescriptorSetLayout] = (void (*)(void))seen_layout;
    uint64_t gl = galloc(8);
    CHECK_EQ(VKR(G("vkCreateDescriptorSetLayout", dev, gput(&lci, sizeof lci), 0, gl)), VK_SUCCESS);
    o->fns->f[VKG_vkCreateDescriptorSetLayout] = (void (*)(void))g_real_layout;
    CHECK_EQ(g_seen_n, 3);
    CHECK_EQ(g_seen_bindings[0], 3);
    CHECK_EQ(g_seen_bindings[1], 7);
    CHECK_EQ(g_seen_bindings[2], 8);
    CHECK_EQ(g_seen_counts[1], 1);
    CHECK_EQ(g_seen_counts[2], 64);
    CHECK(g_seen_sampler);
    CHECK_EQ(g_seen_flags[0], 1);
    CHECK_EQ(g_seen_flags[1], 4);
    CHECK_EQ(g_seen_flags[2], 2);
    CHECK_EQ(memcmp(g_mem + gb, b, sizeof b), 0);
    CHECK_EQ(memcmp(g_mem + gf, flags, sizeof flags), 0);
    lci.pNext = NULL;
    VkDescriptorSetLayoutSupport sup = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT };
    uint64_t gsup = gput(&sup, sizeof sup);
    G("vkGetDescriptorSetLayoutSupport", dev, gput(&lci, sizeof lci), gsup);
    CHECK_EQ(rl_ld32(g_mem, gsup + 16), VK_TRUE);
    G("vkDestroyDescriptorSetLayout", dev, g64(gl), 0);
    G("vkDestroySampler", dev, sampler, 0);
    G("vkDestroyDevice", dev, 0);
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
}

static PFN_vkBeginCommandBuffer g_real_begin;
static bool g_begin_inherits, g_begin_bare;
static VkCommandBuffer g_begin_cb;

static VkResult seen_begin(VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi)
{
    g_begin_cb = cb;
    g_begin_bare = !bi->pInheritanceInfo;
    g_begin_inherits = bi->pInheritanceInfo &&
                       bi->pInheritanceInfo->sType == VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO &&
                       !bi->pInheritanceInfo->renderPass;
    return g_real_begin(cb, bi);
}

static void record_fill_bare(uint64_t cb, uint64_t buf, uint32_t value, const VkCommandBufferInheritanceInfo *inh)
{
    VkCommandBufferBeginInfo bi = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .pInheritanceInfo = inh ? GP(gput(inh, sizeof *inh)) : NULL,
    };
    uint64_t gbi = gput(&bi, sizeof bi);
    CHECK_EQ(VKR(G("vkBeginCommandBuffer", cb, gbi)), VK_SUCCESS);
    if (!inh)
        CHECK_EQ(g64(gbi + 24), 0);
    G("vkCmdFillBuffer", cb, buf, 0, VK_WHOLE_SIZE, value);
    VkMemoryBarrier mb = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
    };
    G("vkCmdPipelineBarrier", cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
      gput(&mb, sizeof mb), 0, 0, 0, 0);
    CHECK_EQ(VKR(G("vkEndCommandBuffer", cb)), VK_SUCCESS);
}

TEST(vk_secondary_begun_without_inheritance_info_records_into_a_primary)
{
    CHECK_EQ(boot(NULL), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pds[8];
    CHECK(physical_devices(pds, 8) > 0);
    uint64_t dev = make_device(pds[0], queue_family(pds[0], 0), NULL, 0);
    CHECK(dev != 0);
    uint64_t gq = galloc(8);
    G("vkGetDeviceQueue", dev, 0, 0, gq);
    uint64_t queue = g64(gq);
    mapped_buf b;
    CHECK_EQ(make_mapped(pds[0], dev, 64, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &b), 0);
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    uint64_t gpool = galloc(8);
    CHECK_EQ(VKR(G("vkCreateCommandPool", dev, gput(&pci, sizeof pci), 0, gpool)), VK_SUCCESS);
    VkCommandBufferAllocateInfo cai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = (VkCommandPool)GP(g64(gpool)),
        .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY,
        .commandBufferCount = 2,
    };
    uint64_t gcb = galloc(16);
    CHECK_EQ(VKR(G("vkAllocateCommandBuffers", dev, gput(&cai, sizeof cai), gcb)), VK_SUCCESS);
    uint64_t cb = g64(gcb);
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    uint64_t gf = galloc(8);
    CHECK_EQ(VKR(G("vkCreateFence", dev, gput(&fci, sizeof fci), 0, gf)), VK_SUCCESS);
    uint64_t fence = g64(gf);
    vkf_obj *o = vkf_obj_of(cb, VKG_KIND_VkCommandBuffer);
    CHECK(o != NULL);
    void *secondary = o->host;
    g_real_begin = (PFN_vkBeginCommandBuffer)o->fns->f[VKG_vkBeginCommandBuffer];
    o->fns->f[VKG_vkBeginCommandBuffer] = (void (*)(void))seen_begin;
    record_fill_bare(cb, b.buf, 0x33333333u, NULL);
    CHECK(g_begin_bare);
    CHECK(o->as_primary);
    CHECK(o->host != secondary && o->other == secondary);
    CHECK(g_begin_cb == o->host);
    CHECK(vkf_obj_find_host(VKG_KIND_VkCommandBuffer, o->host) == o);
    CHECK(vkf_obj_find_host(VKG_KIND_VkCommandBuffer, secondary) == NULL);
    CHECK_EQ(submit_and_read(dev, queue, cb, fence, &b, false), 0x33333333u);
    CHECK_EQ(submit_and_read(dev, queue, cb, fence, &b, true), 0x33333333u);
    VkCommandBufferInheritanceInfo inh = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO };
    record_fill_bare(cb, b.buf, 0x44444444u, &inh);
    CHECK(g_begin_inherits);
    CHECK(!o->as_primary);
    CHECK(o->host == secondary && g_begin_cb == secondary);
    CHECK_EQ(submit_and_read(dev, queue, cb, fence, &b, false), 0x44444444u);
    record_fill_bare(cb, b.buf, 0x55555555u, NULL);
    CHECK(o->as_primary && g_begin_bare);
    CHECK_EQ(submit_and_read(dev, queue, cb, fence, &b, false), 0x55555555u);
    o->fns->f[VKG_vkBeginCommandBuffer] = (void (*)(void))g_real_begin;
    G("vkFreeCommandBuffers", dev, g64(gpool), 1, gcb);
    record_fill_bare(g64(gcb + 8), b.buf, 0x66666666u, NULL);
    CHECK_EQ(submit_and_read(dev, queue, g64(gcb + 8), fence, &b, false), 0x66666666u);
    G("vkDestroyFence", dev, fence, 0);
    G("vkDestroyCommandPool", dev, g64(gpool), 0);
    G("vkDestroyBuffer", dev, b.buf, 0);
    G("vkFreeMemory", dev, b.mem, 0);
    G("vkDestroyDevice", dev, 0);
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
}

/** @brief Allocates a secondary from pool into gcb, begins it without inheritance info, records a fill of value that waits for the event at gev and submits it with fence. */
static void submit_secondary_waiting(free_rig *r, uint64_t pool, uint64_t gev, uint32_t value, uint64_t fence, uint64_t gcb,
                                     uint64_t inheritance)
{
    VkCommandBufferAllocateInfo cai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = (VkCommandPool)GP(pool),
        .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY,
        .commandBufferCount = 1,
    };
    CHECK_EQ(VKR(G("vkAllocateCommandBuffers", r->dev, gput(&cai, sizeof cai), gcb)), VK_SUCCESS);
    uint64_t cb = g64(gcb);
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .pInheritanceInfo = GP(inheritance) };
    CHECK_EQ(VKR(G("vkBeginCommandBuffer", cb, gput(&bi, sizeof bi))), VK_SUCCESS);
    vkf_obj *o = vkf_obj_of(cb, VKG_KIND_VkCommandBuffer);
    CHECK(o != NULL && o->as_primary == !inheritance);
    G("vkCmdWaitEvents", cb, 1, gev, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 0);
    G("vkCmdFillBuffer", cb, r->b.buf, 0, VK_WHOLE_SIZE, value);
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    G("vkCmdPipelineBarrier", cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, gput(&mb, sizeof mb), 0, 0, 0, 0);
    CHECK_EQ(VKR(G("vkEndCommandBuffer", cb)), VK_SUCCESS);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = GP(gput(&cb, 8)) };
    CHECK_EQ(VKR(G("vkQueueSubmit", r->queue, 1, gput(&si, sizeof si), fence)), VK_SUCCESS);
}

/** @brief Lets the submit waiting on the event at gev run, waits for the fence at gf and has the layer look at what it retired. */
static void release_and_settle(free_rig *r, uint64_t gev, uint64_t gf, uint32_t value)
{
    CHECK_EQ(VKR(G("vkSetEvent", r->dev, g64(gev))), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkWaitForFences", r->dev, 1, gf, VK_TRUE, UINT64_MAX)), VK_SUCCESS);
    CHECK_EQ(g32(r->b.ptr + 60), value);
    CHECK_EQ(VKR(G("vkQueueWaitIdle", r->queue)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkQueueSubmit", r->queue, 0, 0, 0)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkResetFences", r->dev, 1, gf)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkResetEvent", r->dev, g64(gev))), VK_SUCCESS);
}

TEST(vk_a_secondary_begun_as_a_primary_and_let_go_while_pending_goes_once_done)
{
    free_rig r;
    free_rig_up(&r);
    VkEventCreateInfo eci = { .sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO };
    uint64_t gev = galloc(8);
    CHECK_EQ(VKR(G("vkCreateEvent", r.dev, gput(&eci, sizeof eci), 0, gev)), VK_SUCCESS);
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    uint64_t gf = galloc(8);
    CHECK_EQ(VKR(G("vkCreateFence", r.dev, gput(&fci, sizeof fci), 0, gf)), VK_SUCCESS);
    uint64_t fence = g64(gf);
    g_watch = (VkFence)GP(fence);
    uint64_t gcb = galloc(8);
    submit_secondary_waiting(&r, r.pool, gev, 0x77777777u, fence, gcb, 0);
    G("vkFreeCommandBuffers", r.dev, r.pool, 1, gcb);
    unsigned at_free = g_freed;
    release_and_settle(&r, gev, gf, 0x77777777u);
    t_note("  %u host frees at the guest's free, %u after, %u early\n", at_free, g_freed, g_freed_early);
    CHECK_EQ(at_free, 0);
    CHECK_EQ(g_freed_early, 0);
    CHECK_EQ(g_freed, 2);
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    uint64_t gpool = galloc(8);
    CHECK_EQ(VKR(G("vkCreateCommandPool", r.dev, gput(&pci, sizeof pci), 0, gpool)), VK_SUCCESS);
    submit_secondary_waiting(&r, g64(gpool), gev, 0x78787878u, fence, gcb, 0);
    G("vkDestroyCommandPool", r.dev, g64(gpool), 0);
    unsigned at_destroy = g_pools_destroyed;
    release_and_settle(&r, gev, gf, 0x78787878u);
    t_note("  %u pool destroys at the guest's destroy, %u after, %u early\n", at_destroy, g_pools_destroyed,
            g_pools_destroyed_early);
    CHECK_EQ(at_destroy, 0);
    CHECK_EQ(g_pools_destroyed_early, 0);
    CHECK_EQ(g_pools_destroyed, 1);
    CHECK_EQ(g_freed, 2);
    g_watch = NULL;
    G("vkDestroyFence", r.dev, fence, 0);
    G("vkDestroyEvent", r.dev, g64(gev), 0);
    free_rig_down(&r);
}

static VkCommandBuffer g_pending_begin;

static VkResult reject_pending_begin(VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi)
{
    return cb == g_pending_begin ? VK_ERROR_INITIALIZATION_FAILED : g_real_begin(cb, bi);
}

TEST(vk_rebegin_uses_a_new_backing_while_the_previous_recording_is_pending)
{
    free_rig r;
    free_rig_up(&r);
    VkEventCreateInfo eci = { .sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO };
    uint64_t gev = galloc(8);
    CHECK_EQ(VKR(G("vkCreateEvent", r.dev, gput(&eci, sizeof eci), 0, gev)), VK_SUCCESS);
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    uint64_t gf = galloc(8);
    CHECK_EQ(VKR(G("vkCreateFence", r.dev, gput(&fci, sizeof fci), 0, gf)), VK_SUCCESS);
    uint64_t fence = g64(gf), gcb = galloc(8);
    VkCommandBufferInheritanceInfo inh = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO };
    uint64_t gi = gput(&inh, sizeof inh);
    vkf_obj *d = vkf_obj_of(r.dev, VKG_KIND_VkDevice);
    CHECK(d != NULL);
    for (unsigned mode = 0; mode < 2; mode++) {
        uint64_t inheritance = mode ? gi : 0;
        submit_secondary_waiting(&r, r.pool, gev, 0x77665544u, fence, gcb, inheritance);
        uint64_t cb = g64(gcb);
        vkf_obj *o = vkf_obj_of(cb, VKG_KIND_VkCommandBuffer);
        CHECK(o != NULL);
        VkCommandBuffer previous = o->host;
        CHECK_EQ(VKR(G("vkGetFenceStatus", r.dev, fence)), VK_NOT_READY);
        g_real_begin = VKF_FN(d->fns, vkBeginCommandBuffer);
        g_pending_begin = previous;
        d->fns->f[VKG_vkBeginCommandBuffer] = (void (*)(void))reject_pending_begin;
        VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .pInheritanceInfo = GP(inheritance) };
        int32_t begin = VKR(G("vkBeginCommandBuffer", cb, gput(&bi, sizeof bi)));
        d->fns->f[VKG_vkBeginCommandBuffer] = (void (*)(void))g_real_begin;
        bool replaced = o->host != previous;
        if (begin == VK_SUCCESS)
            CHECK_EQ(VKR(G("vkEndCommandBuffer", cb)), VK_SUCCESS);
        release_and_settle(&r, gev, gf, 0x77665544u);
        CHECK_EQ(begin, VK_SUCCESS);
        CHECK(replaced);
        CHECK(vkf_obj_find_host(VKG_KIND_VkCommandBuffer, previous) == NULL);
        G("vkFreeCommandBuffers", r.dev, r.pool, 1, gcb);
    }
    G("vkDestroyFence", r.dev, fence, 0);
    G("vkDestroyEvent", r.dev, g64(gev), 0);
    free_rig_down(&r);
}

static void bits_put(uint8_t *b, unsigned *at, uint32_t v, unsigned n)
{
    for (unsigned i = 0; i < n; i++, (*at)++)
        if (v >> i & 1)
            b[*at / 8] |= (uint8_t)(1u << (*at % 8));
}

/** @brief A BC7 mode 6 block: endpoint 0 red, endpoint 1 green, both opaque; texel 0 takes endpoint 0, the rest endpoint 1. */
static void bc7_red_green(uint8_t *b)
{
    memset(b, 0, 16);
    unsigned at = 0;
    bits_put(b, &at, 1u << 6, 7);
    const uint32_t ep[8] = { 127, 0, 0, 127, 0, 0, 127, 127 };
    for (int i = 0; i < 8; i++)
        bits_put(b, &at, ep[i], 7);
    bits_put(b, &at, 1, 1);
    bits_put(b, &at, 1, 1);
    bits_put(b, &at, 0, 3);
    for (int i = 1; i < 16; i++)
        bits_put(b, &at, 15, 4);
}

static uint32_t texel(const uint8_t *out, int i) { return rl_ld32(out, 4u * (unsigned)i); }

TEST(vk_bc_decoder_vectors)
{
    uint8_t out[4 * 4 * 8];
    const vkf_decode_format *bc1 = vkf_decode_format_of(VK_FORMAT_BC1_RGBA_UNORM_BLOCK);
    const vkf_decode_format *bc1rgb = vkf_decode_format_of(VK_FORMAT_BC1_RGB_SRGB_BLOCK);
    CHECK(bc1 && bc1rgb && !vkf_decode_format_of(VK_FORMAT_R8G8B8A8_UNORM));
    CHECK_EQ(bc1->host, VK_FORMAT_R8G8B8A8_UNORM);
    CHECK_EQ(bc1rgb->host, VK_FORMAT_R8G8B8A8_SRGB);
    const uint8_t red_blue[8] = { 0x00, 0xF8, 0x1F, 0x00, 0x00, 0x55, 0xAA, 0xFF };
    vkf_decode_block(bc1, red_blue, out);
    CHECK_EQ(texel(out, 0), 0xFF0000FFu);
    CHECK_EQ(texel(out, 4), 0xFFFF0000u);
    CHECK_EQ(texel(out, 8), 0xFF5500AAu);
    CHECK_EQ(texel(out, 12), 0xFFAA0055u);
    const uint8_t three[8] = { 0x1F, 0x00, 0x00, 0xF8, 0xFF, 0xFF, 0xFF, 0xFF };
    vkf_decode_block(bc1, three, out);
    CHECK_EQ(texel(out, 5), 0);
    vkf_decode_block(bc1rgb, three, out);
    CHECK_EQ(texel(out, 5), 0xFF000000u);

    uint8_t bc3[16] = { 255, 0 };
    unsigned at = 16;
    for (int i = 0; i < 16; i++)
        bits_put(bc3, &at, i & 1, 3);
    memcpy(bc3 + 8, red_blue, 8);
    vkf_decode_block(vkf_decode_format_of(VK_FORMAT_BC3_UNORM_BLOCK), bc3, out);
    CHECK_EQ(texel(out, 0), 0xFF0000FFu);
    CHECK_EQ(texel(out, 1), 0x000000FFu);
    CHECK_EQ(texel(out, 5), 0x00FF0000u);

    uint8_t bc4[8] = { 200, 100 };
    at = 16;
    for (int i = 0; i < 16; i++)
        bits_put(bc4, &at, (uint32_t)i % 3, 3);
    vkf_decode_block(vkf_decode_format_of(VK_FORMAT_BC4_UNORM_BLOCK), bc4, out);
    CHECK_EQ(out[0], 200);
    CHECK_EQ(out[1], 100);
    CHECK_EQ(out[2], 186);
    const uint8_t bc4s[8] = { 0x80, 0x7F, 0, 0, 0, 0, 0, 0 };
    vkf_decode_block(vkf_decode_format_of(VK_FORMAT_BC4_SNORM_BLOCK), bc4s, out);
    CHECK_EQ(out[0], 0x81);
    CHECK_EQ(out[15], 0x81);

    uint8_t bc5[16];
    memcpy(bc5, bc4, 8);
    memcpy(bc5 + 8, bc4s, 8);
    vkf_decode_block(vkf_decode_format_of(VK_FORMAT_BC5_UNORM_BLOCK), bc5, out);
    CHECK_EQ(out[0], 200);
    CHECK_EQ(out[1], 0x80);
    CHECK_EQ(out[2], 100);
    CHECK_EQ(out[3], 0x80);

    uint8_t bc7[16];
    bc7_red_green(bc7);
    vkf_decode_block(vkf_decode_format_of(VK_FORMAT_BC7_UNORM_BLOCK), bc7, out);
    CHECK_EQ(texel(out, 0), 0xFF0101FFu);
    for (int i = 1; i < 16; i++)
        CHECK_EQ(texel(out, i), 0xFF01FF01u);

    const uint8_t r4g4 = 0xA5;
    vkf_decode_block(vkf_decode_format_of(VK_FORMAT_R4G4_UNORM_PACK8), &r4g4, out);
    CHECK_EQ(out[0], 0xAA);
    CHECK_EQ(out[1], 0x55);
}

/** @brief Allocates guest memory of the type the guest would pick and binds the image to it; returns the memory. */
static uint64_t bind_image(uint64_t pd, uint64_t dev, uint64_t image, VkMemoryRequirements *req)
{
    uint64_t greq = galloc(sizeof *req);
    G("vkGetImageMemoryRequirements", dev, image, greq);
    memcpy(req, g_mem + greq, sizeof *req);
    uint32_t t = memory_type(pd, req->memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req->size, .memoryTypeIndex = t };
    uint64_t gm = galloc(8);
    if (t == UINT32_MAX || VKR(G("vkAllocateMemory", dev, gput(&mai, sizeof mai), 0, gm)) != VK_SUCCESS)
        return 0;
    if (VKR(G("vkBindImageMemory", dev, image, g64(gm), 0)) != VK_SUCCESS)
        return 0;
    return g64(gm);
}

static PFN_vkCreateImage host_inspect_create_image;

static VkResult VKAPI_PTR host_inspect_create(VkDevice dev, const VkImageCreateInfo *ci,
                                              const VkAllocationCallbacks *allocator, VkImage *out)
{
    VkImageCreateInfo host = *ci;
    host.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    return host_inspect_create_image(dev, &host, allocator, out);
}

static int32_t create_host_inspectable_image(uint64_t dev, const VkImageCreateInfo *ci, uint64_t out)
{
    vkf_obj *o = vkf_obj_of(dev, VKG_KIND_VkDevice);
    host_inspect_create_image = VKF_FN(o->fns, vkCreateImage);
    o->fns->f[VKG_vkCreateImage] = (void (*)(void))host_inspect_create;
    int32_t r = VKR(G("vkCreateImage", dev, gput(ci, sizeof *ci), 0, out));
    o->fns->f[VKG_vkCreateImage] = (void (*)(void))host_inspect_create_image;
    return r;
}

static uint64_t make_bc_image(uint64_t dev, VkFormat format, uint32_t w, uint32_t h)
{
    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = { w, h, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    uint64_t gi = galloc(8);
    if (create_host_inspectable_image(dev, &ici, gi) != VK_SUCCESS)
        return 0;
    return g64(gi);
}

/** @brief Records a copy of the host image behind a guest image to a buffer, on the host side (the guest's would be dropped). */
static void host_read_back(uint64_t cb, uint64_t image, uint64_t buf, uint64_t offset, uint32_t w, uint32_t h)
{
    vkf_obj *o = vkf_obj_of(cb, VKG_KIND_VkCommandBuffer);
    VkBufferImageCopy r = { .bufferOffset = offset, .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { w, h, 1 } };
    ((PFN_vkCmdCopyImageToBuffer)o->fns->f[VKG_vkCmdCopyImageToBuffer])(o->host, (VkImage)GP(image), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                                        (VkBuffer)GP(buf), 1, &r);
}

#define BW 8
#define BH 8

/** @brief The texels of a w x h image of format f whose blocks are blocks, rows of blocks packed. */
static void decode_image(VkFormat format, const uint8_t *blocks, uint32_t w, uint32_t h, uint8_t *out)
{
    const vkf_decode_format *f = vkf_decode_format_of(format);
    vkf_decode_region(f, blocks, (w / 4) * f->block_bytes, (w / 4) * (h / 4) * f->block_bytes, w, h, 1, out);
}

static VkResult submit_bc_upload(uint64_t dev, uint64_t queue, uint64_t cb, unsigned mode)
{
    uint64_t gcb = gput(&cb, 8);
    VkSubmitInfo plain = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = GP(gcb) };
    if (!mode)
        return VKR(G("vkQueueSubmit", queue, 1, gput(&plain, sizeof plain), 0));

    bool separate = mode == 2 || mode == 4;
    unsigned index = separate ? 1 : 0;
    VkSemaphoreCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    uint64_t gs = galloc(8);
    VkResult r = VKR(G("vkCreateSemaphore", dev, gput(&ci, sizeof ci), 0, gs));
    if (r != VK_SUCCESS)
        return r;
    VkSubmitInfo signal = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .signalSemaphoreCount = 1, .pSignalSemaphores = GP(gs) };
    r = VKR(G("vkQueueSubmit", queue, 1, gput(&signal, sizeof signal), 0));
    if (r == VK_SUCCESS && mode <= 2) {
        VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkSubmitInfo batch[2] = { { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO }, { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO } };
        batch[index] = plain;
        batch[0].waitSemaphoreCount = 1;
        batch[0].pWaitSemaphores = GP(gs);
        batch[0].pWaitDstStageMask = GP(gput(&stage, sizeof stage));
        r = VKR(G("vkQueueSubmit", queue, index + 1, gput(batch, sizeof batch), 0));
    } else if (r == VK_SUCCESS) {
        VkSemaphoreSubmitInfo wait = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = GP(g64(gs)),
                                        .stageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT };
        VkCommandBufferSubmitInfo cmd = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = GP(cb),
                                           .deviceMask = 1 };
        VkSubmitInfo2 batch[2] = { { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2 }, { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2 } };
        batch[index].commandBufferInfoCount = 1;
        batch[index].pCommandBufferInfos = GP(gput(&cmd, sizeof cmd));
        batch[0].waitSemaphoreInfoCount = 1;
        batch[0].pWaitSemaphoreInfos = GP(gput(&wait, sizeof wait));
        r = VKR(G("vkQueueSubmit2", queue, index + 1, gput(batch, sizeof batch), 0));
    }
    VkResult done = VKR(G("vkQueueWaitIdle", queue));
    G("vkDestroySemaphore", dev, g64(gs), 0);
    return r != VK_SUCCESS ? r : done;
}

/**
 * @brief Uploads a BC1 and a BC7 image through vkCmdCopyBufferToImage (the
 * BC7 one by the copy2 command), copies the BC7 one to another BC7 image,
 * reads the host images back and counts the texels that differ from the
 * decoded blocks. The blocks are written after the commands are recorded.
 */
static uint32_t bc_upload_scene(uint64_t pd, uint64_t dev, uint32_t qf, bool disjoint_alias, unsigned wait_mode)
{
    uint64_t gq = galloc(8);
    G("vkGetDeviceQueue", dev, qf, 0, gq);
    uint64_t queue = g64(gq);
    mapped_buf up, rb;
    const uint32_t bc1_bytes = (BW / 4) * (BH / 4) * 8, bc7_bytes = (BW / 4) * (BH / 4) * 16;
    VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (!disjoint_alias)
        usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (make_mapped(pd, dev, 4096, usage, &up) ||
        make_mapped(pd, dev, 3 * BW * BH * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb))
        return UINT32_MAX;
    uint64_t alias = 0;
    if (disjoint_alias) {
        const VkBufferCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 32,
                                        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
        uint64_t ga = galloc(8), gr = galloc(sizeof(VkMemoryRequirements));
        if (VKR(G("vkCreateBuffer", dev, gput(&ci, sizeof ci), 0, ga)) != VK_SUCCESS)
            return UINT32_MAX;
        alias = g64(ga);
        G("vkGetBufferMemoryRequirements", dev, alias, gr);
        VkMemoryRequirements requirements;
        memcpy(&requirements, g_mem + gr, sizeof requirements);
        VkDeviceSize offset = 2048;
        if (offset % requirements.alignment || requirements.size > 4096 - offset ||
            VKR(G("vkBindBufferMemory", dev, alias, up.mem, offset)) != VK_SUCCESS)
            return UINT32_MAX;
    }
    memset(g_mem + rb.ptr, 0xEE, 3 * BW * BH * 4);
    uint64_t img1 = make_bc_image(dev, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, BW, BH);
    uint64_t img7 = make_bc_image(dev, VK_FORMAT_BC7_UNORM_BLOCK, BW, BH);
    uint64_t img7b = make_bc_image(dev, VK_FORMAT_BC7_UNORM_BLOCK, BW, BH);
    if (!img1 || !img7 || !img7b)
        return UINT32_MAX;
    VkMemoryRequirements req;
    uint64_t m1 = bind_image(pd, dev, img1, &req);
    if (req.size != (bc1_bytes + req.alignment - 1) / req.alignment * req.alignment)
        return UINT32_MAX - 1;
    uint64_t m7 = bind_image(pd, dev, img7, &req), m7b = bind_image(pd, dev, img7b, &req);
    if (!m1 || !m7 || !m7b)
        return UINT32_MAX - 2;
    VkImageViewCreateInfo vci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = (VkImage)GP(img7),
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_BC7_UNORM_BLOCK,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    uint64_t gv = galloc(8);
    if (VKR(G("vkCreateImageView", dev, gput(&vci, sizeof vci), 0, gv)) != VK_SUCCESS)
        return UINT32_MAX - 3;

    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qf };
    uint64_t gpool = galloc(8);
    G("vkCreateCommandPool", dev, gput(&pci, sizeof pci), 0, gpool);
    VkCommandBufferAllocateInfo cai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = (VkCommandPool)GP(g64(gpool)),
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    uint64_t gcb = galloc(8);
    G("vkAllocateCommandBuffers", dev, gput(&cai, sizeof cai), gcb);
    uint64_t cb = g64(gcb);
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    G("vkBeginCommandBuffer", cb, gput(&bi, sizeof bi));
    const uint64_t imgs[3] = { img1, img7, img7b };
    for (int i = 0; i < 3; i++)
        barrier(cb, imgs[i], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkBufferImageCopy r1 = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { BW, BH, 1 } };
    G("vkCmdCopyBufferToImage", cb, up.buf, img1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, gput(&r1, sizeof r1));
    VkBufferImageCopy2 r7 = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2,
        .bufferOffset = 64,
        .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .imageExtent = { BW, BH, 1 },
    };
    VkCopyBufferToImageInfo2 ci2 = {
        .sType = VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2,
        .srcBuffer = (VkBuffer)GP(up.buf),
        .dstImage = (VkImage)GP(img7),
        .dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .regionCount = 1,
        .pRegions = GP(gput(&r7, sizeof r7)),
    };
    G("vkCmdCopyBufferToImage2", cb, gput(&ci2, sizeof ci2));
    barrier(cb, img7, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT);
    VkImageCopy ic = {
        .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .extent = { BW, BH, 1 },
    };
    G("vkCmdCopyImage", cb, img7, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img7b, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
      gput(&ic, sizeof ic));
    barrier(cb, img1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT);
    barrier(cb, img7b, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT);
    host_read_back(cb, img1, rb.buf, 0, BW, BH);
    host_read_back(cb, img7, rb.buf, BW * BH * 4, BW, BH);
    host_read_back(cb, img7b, rb.buf, 2 * BW * BH * 4, BW, BH);
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    G("vkCmdPipelineBarrier", cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, gput(&mb, sizeof mb), 0, 0, 0, 0);
    G("vkEndCommandBuffer", cb);

    const uint8_t bc1[4][8] = {
        { 0x00, 0xF8, 0x1F, 0x00, 0x00, 0x55, 0xAA, 0xFF },
        { 0x1F, 0x00, 0x00, 0xF8, 0xE4, 0xE4, 0xE4, 0xE4 },
        { 0xE0, 0x07, 0x00, 0xF8, 0x1B, 0x1B, 0x1B, 0x1B },
        { 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
    };
    uint8_t *src = g_mem + up.ptr;
    memcpy(src, bc1, bc1_bytes);
    for (uint32_t b = 0; b < bc7_bytes / 16; b++) {
        bc7_red_green(src + 64 + 16 * b);
        src[64 + 16 * b + 15] ^= (uint8_t)(b << 4);
    }
    if (submit_bc_upload(dev, queue, cb, wait_mode) != VK_SUCCESS || VKR(G("vkQueueWaitIdle", queue)) != VK_SUCCESS)
        return UINT32_MAX - 4;

    uint8_t want[3][BW * BH * 4];
    decode_image(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, src, BW, BH, want[0]);
    decode_image(VK_FORMAT_BC7_UNORM_BLOCK, src + 64, BW, BH, want[1]);
    memcpy(want[2], want[1], sizeof want[1]);
    uint32_t bad = 0;
    for (int i = 0; i < 3; i++)
        for (uint32_t p = 0; p < BW * BH; p++)
            bad += rl_ld32(g_mem, rb.ptr + (uint64_t)i * BW * BH * 4 + 4 * p) != rl_ld32(want[i], 4 * p);
    t_note("  BC1 texel 0 0x%08x, BC7 texel 1 0x%08x, copied BC7 texel 1 0x%08x, %u bad\n", rl_ld32(g_mem, rb.ptr),
            rl_ld32(g_mem, rb.ptr + BW * BH * 4 + 4), rl_ld32(g_mem, rb.ptr + 2 * BW * BH * 4 + 4), bad);

    G("vkDestroyCommandPool", dev, g64(gpool), 0);
    G("vkDestroyImageView", dev, g64(gv), 0);
    for (int i = 0; i < 3; i++)
        G("vkDestroyImage", dev, imgs[i], 0);
    G("vkFreeMemory", dev, m1, 0);
    G("vkFreeMemory", dev, m7, 0);
    G("vkFreeMemory", dev, m7b, 0);
    if (alias)
        G("vkDestroyBuffer", dev, alias, 0);
    G("vkDestroyBuffer", dev, up.buf, 0);
    G("vkFreeMemory", dev, up.mem, 0);
    G("vkDestroyBuffer", dev, rb.buf, 0);
    G("vkFreeMemory", dev, rb.mem, 0);
    return bad;
}

static void check_bc_upload_scene(bool disjoint_alias, unsigned wait_mode)
{
    CHECK_EQ(boot(NULL), 0);
    rl_switch_declare_settings();
    CHECK_EQ(rl_settings_set("vk.decode_bc", "on"), RL_SETTING_OK);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pds[8];
    CHECK(physical_devices(pds, 8) > 0);
    uint32_t qf = queue_family(pds[0], VK_QUEUE_GRAPHICS_BIT);
    uint64_t dev = make_device(pds[0], qf, NULL, 0);
    CHECK(dev != 0);
    CHECK(vkf_obj_of(dev, VKG_KIND_VkDevice)->dev->decoding);
    CHECK_EQ(bc_upload_scene(pds[0], dev, qf, disjoint_alias, wait_mode), 0);
    G("vkDestroyDevice", dev, 0);
    G("vkDestroyInstance", g_inst, 0);
    CHECK_EQ(rl_vk_live_handles(), 0);
    rl_settings_reset();
}

TEST(vk_bc_uploads_decode_at_submit) { check_bc_upload_scene(false, 0); }
TEST(vk_bc_uploads_ignore_disjoint_gpu_writable_aliases) { check_bc_upload_scene(true, 0); }
TEST(vk_bc_cpu_upload_with_submit_wait) { check_bc_upload_scene(false, 1); }
TEST(vk_bc_cpu_upload_after_submit_wait) { check_bc_upload_scene(false, 2); }
TEST(vk_bc_cpu_upload_with_submit2_wait) { check_bc_upload_scene(false, 3); }
TEST(vk_bc_cpu_upload_after_submit2_wait) { check_bc_upload_scene(false, 4); }

/** @brief The features the Switch has for BC formats that every host format standing in for them has too (not min/max filtering). */
#define BC_BASE_FEATURES                                                                                               \
    (VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)

typedef struct bc_answers {
    VkFormatProperties props[VKF_DECODE_FORMATS];
    VkImageFormatProperties image[VKF_DECODE_FORMATS];
    int32_t image_rc[VKF_DECODE_FORMATS];
    VkBool32 bc;
} bc_answers;

static void bc_queries(uint64_t pd, bc_answers *a)
{
    uint64_t gfp = galloc(sizeof(VkFormatProperties)), gip = galloc(sizeof(VkImageFormatProperties));
    for (uint32_t i = 0; i < VKF_DECODE_FORMATS; i++) {
        VkFormat f = i ? (VkFormat)(VK_FORMAT_BC1_RGB_UNORM_BLOCK + i - 1) : VK_FORMAT_R4G4_UNORM_PACK8;
        G("vkGetPhysicalDeviceFormatProperties", pd, f, gfp);
        memcpy(&a->props[i], g_mem + gfp, sizeof a->props[i]);
        memset(g_mem + gip, 0, sizeof(VkImageFormatProperties));
        a->image_rc[i] = VKR(G("vkGetPhysicalDeviceImageFormatProperties", pd, f, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                               VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0, gip));
        memcpy(&a->image[i], g_mem + gip, sizeof a->image[i]);
    }
    uint64_t gf = galloc(sizeof(VkPhysicalDeviceFeatures));
    G("vkGetPhysicalDeviceFeatures", pd, gf);
    a->bc = ((const VkPhysicalDeviceFeatures *)(g_mem + gf))->textureCompressionBC;
}

TEST(vk_bc_sampling_queries_do_not_change_with_decoding)
{
    CHECK_EQ(boot(NULL), 0);
    rl_switch_declare_settings();
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pd = 0;
    CHECK(physical_devices(&pd, 1) == 1);
    static bc_answers off, on;
    CHECK_EQ(rl_settings_set("vk.decode_bc", "off"), RL_SETTING_OK);
    bc_queries(pd, &off);
    CHECK_EQ(rl_settings_set("vk.decode_bc", "on"), RL_SETTING_OK);
    bc_queries(pd, &on);
    unsigned compared = 0;
    for (uint32_t i = 0; i < VKF_DECODE_FORMATS; i++) {
        if (!(off.props[i].optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
            continue;
        const VkImageFormatProperties *a = &off.image[i], *b = &on.image[i];
        if (a->maxResourceSize != b->maxResourceSize)
            t_note("  format index %u: maxResourceSize 0x%llx, decoded 0x%llx\n", i, (unsigned long long)a->maxResourceSize,
                    (unsigned long long)b->maxResourceSize);
        if (on.props[i].optimalTilingFeatures != off.props[i].optimalTilingFeatures)
            t_note("  format index %u: optimal features 0x%x, decoded 0x%x\n", i, off.props[i].optimalTilingFeatures,
                    on.props[i].optimalTilingFeatures);
        CHECK_EQ(on.props[i].optimalTilingFeatures & BC_BASE_FEATURES, off.props[i].optimalTilingFeatures & BC_BASE_FEATURES);
        CHECK_EQ(on.props[i].linearTilingFeatures, off.props[i].linearTilingFeatures);
        CHECK_EQ(on.image_rc[i], off.image_rc[i]);
        CHECK(!memcmp(&a->maxExtent, &b->maxExtent, sizeof a->maxExtent));
        CHECK_EQ(a->maxMipLevels, b->maxMipLevels);
        CHECK_EQ(a->maxArrayLayers, b->maxArrayLayers);
        CHECK_EQ(a->sampleCounts, b->sampleCounts);
        compared++;
    }
    t_note("  %u of %u formats the host samples answer the same with vk.decode_bc on\n", compared, VKF_DECODE_FORMATS);
    CHECK_EQ(on.bc, off.bc);
    G("vkDestroyInstance", g_inst, 0);
    rl_settings_reset();
}

static PFN_vkGetPhysicalDeviceFormatProperties g_real_format_props;

/** @brief The host's format features, none for BC1 to BC7 (a GPU without them). */
static void no_bc_format_props(VkPhysicalDevice pd, VkFormat f, VkFormatProperties *p)
{
    g_real_format_props(pd, f, p);
    if (f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_BC7_SRGB_BLOCK)
        memset(p, 0, sizeof *p);
}

static void *no_bc_gipa(void *inst, const char *name)
{
    void *r = fake_gipa(inst, name);
    if (r && inst && !strcmp(name, "vkGetPhysicalDeviceFormatProperties")) {
        memcpy(&g_real_format_props, &r, sizeof r);
        void (*f)(void) = (void (*)(void))no_bc_format_props;
        memcpy(&r, &f, sizeof r);
    }
    return r;
}

TEST(vk_bc_a_host_without_bc_shows_the_switch_features)
{
    void *real = rl_hostlib_vulkan_gipa();
    memcpy(&g_real_gipa, &real, sizeof real);
    g_drop_feature = (int)(offsetof(VkPhysicalDeviceFeatures, textureCompressionBC) / sizeof(VkBool32));
    void *(*fg)(void *, const char *) = no_bc_gipa;
    void *gipa;
    memcpy(&gipa, &fg, sizeof gipa);
    CHECK_EQ(boot_with(NULL, gipa), 0);
    rl_switch_declare_settings();
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pd = 0;
    CHECK(physical_devices(&pd, 1) == 1);
    static bc_answers a;
    bc_queries(pd, &a);
    CHECK(a.bc);
    for (uint32_t i = 1; i < VKF_DECODE_FORMATS; i++) {
        VkFormatProperties s = vkf_switch_format_props((VkFormat)(VK_FORMAT_BC1_RGB_UNORM_BLOCK + i - 1));
        CHECK_EQ(a.props[i].optimalTilingFeatures & BC_BASE_FEATURES, s.optimalTilingFeatures & BC_BASE_FEATURES);
        CHECK_EQ(a.props[i].optimalTilingFeatures & (VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT), 0);
        CHECK_EQ(a.props[i].optimalTilingFeatures & ~s.optimalTilingFeatures, 0);
        CHECK_EQ(a.props[i].linearTilingFeatures, 0);
        CHECK_EQ(a.image_rc[i], VK_SUCCESS);
        CHECK(a.image[i].maxExtent.width >= 4096);
    }
    VkPhysicalDeviceFeatures want = { .textureCompressionBC = VK_TRUE };
    uint64_t dev;
    CHECK_EQ(create_device(pd, gput(&want, sizeof want), &dev), VK_SUCCESS);
    vkf_dev *d = vkf_obj_of(dev, VKG_KIND_VkDevice)->dev;
    CHECK(d->decoding);
    CHECK_EQ(d->decode_host[vkf_decode_index(VK_FORMAT_BC7_SRGB_BLOCK)], VK_FORMAT_R8G8B8A8_SRGB);
    CHECK_EQ(bc_upload_scene(pd, dev, 0, false, 0), 0);
    finish(dev);
    rl_settings_reset();
}

static PFN_vkGetPhysicalDeviceFormatProperties g_real_depth_props;

/** @brief The host's format features, none for D24S8 and X8D24 (an AMD GPU). */
static void no_d24_format_props(VkPhysicalDevice pd, VkFormat f, VkFormatProperties *p)
{
    g_real_depth_props(pd, f, p);
    if (f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_X8_D24_UNORM_PACK32)
        memset(p, 0, sizeof *p);
}

static void *no_d24_gipa(void *inst, const char *name)
{
    void *r = g_real_gipa(inst, name);
    if (r && inst && !strcmp(name, "vkGetPhysicalDeviceFormatProperties")) {
        memcpy(&g_real_depth_props, &r, sizeof r);
        void (*f)(void) = (void (*)(void))no_d24_format_props;
        memcpy(&r, &f, sizeof r);
    }
    return r;
}

/**
 * @brief On a host without 24-bit depth the guest still sees D24S8 and
 * X8D24 as sampleable depth attachments (The Forge stops otherwise), and a
 * D24S8 image, its view and a render pass that uses it reach the host as
 * D32S8; the image clears and the render pass begins and ends.
 */
TEST(vk_d24_on_a_host_without_it_is_d32)
{
    void *real = rl_hostlib_vulkan_gipa();
    memcpy(&g_real_gipa, &real, sizeof real);
    void *(*fg)(void *, const char *) = no_d24_gipa;
    void *gipa;
    memcpy(&gipa, &fg, sizeof gipa);
    CHECK_EQ(boot_with(NULL, gipa), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pd = 0;
    CHECK(physical_devices(&pd, 1) == 1);
    const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
    VkFormat fmts[2] = { VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_X8_D24_UNORM_PACK32 };
    for (int i = 0; i < 2; i++) {
        uint64_t gfp = galloc(sizeof(VkFormatProperties));
        G("vkGetPhysicalDeviceFormatProperties", pd, fmts[i], gfp);
        VkFormatProperties fp;
        memcpy(&fp, g_mem + gfp, sizeof fp);
        CHECK_EQ(fp.optimalTilingFeatures & need, need);
        uint64_t gip = galloc(sizeof(VkImageFormatProperties));
        CHECK_EQ(VKR(G("vkGetPhysicalDeviceImageFormatProperties", pd, fmts[i], VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                       VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, 0, gip)),
                 VK_SUCCESS);
    }
    uint64_t dev = make_device(pd, queue_family(pd, 0), NULL, 0);
    CHECK(dev != 0);
    vkf_dev *d = vkf_obj_of(dev, VKG_KIND_VkDevice)->dev;
    CHECK(d->depth24);
    CHECK_EQ(vkf_depth_format(d, VK_FORMAT_D24_UNORM_S8_UINT), VK_FORMAT_D32_SFLOAT_S8_UINT);
    CHECK_EQ(vkf_depth_format(d, VK_FORMAT_X8_D24_UNORM_PACK32), VK_FORMAT_D32_SFLOAT);
    CHECK_EQ(vkf_depth_format(d, VK_FORMAT_D16_UNORM), VK_FORMAT_D16_UNORM);

    VkFormat list[2] = { VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT };
    VkImageFormatListCreateInfo fl = { .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, .viewFormatCount = 2,
                                       .pViewFormats = GP(gput(list, sizeof list)) };
    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = GP(gput(&fl, sizeof fl)),
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_D24_UNORM_S8_UINT,
        .extent = { 16, 16, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
    };
    uint64_t gici = gput(&ici, sizeof ici);
    uint64_t gi = galloc(8);
    CHECK_EQ(VKR(G("vkCreateImage", dev, gici, 0, gi)), VK_SUCCESS);
    CHECK_EQ(g32(gici + offsetof(VkImageCreateInfo, format)), VK_FORMAT_D24_UNORM_S8_UINT);
    uint64_t img = g64(gi);
    VkMemoryRequirements req;
    uint64_t imem = bind_image(pd, dev, img, &req);
    CHECK(imem != 0);
    VkImageViewCreateInfo vci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = (VkImage)GP(img),
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_D24_UNORM_S8_UINT,
        .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 },
    };
    uint64_t gv = galloc(8);
    CHECK_EQ(VKR(G("vkCreateImageView", dev, gput(&vci, sizeof vci), 0, gv)), VK_SUCCESS);
    vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    uint64_t gva = galloc(8);
    CHECK_EQ(VKR(G("vkCreateImageView", dev, gput(&vci, sizeof vci), 0, gva)), VK_SUCCESS);
    VkAttachmentDescription a = {
        .format = VK_FORMAT_D24_UNORM_S8_UINT,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    };
    VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .pDepthStencilAttachment = GP(gput(&ref, sizeof ref)) };
    VkRenderPassCreateInfo rci = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = GP(gput(&a, sizeof a)),
        .subpassCount = 1,
        .pSubpasses = GP(gput(&sub, sizeof sub)),
    };
    uint64_t grp = galloc(8);
    CHECK_EQ(VKR(G("vkCreateRenderPass", dev, gput(&rci, sizeof rci), 0, grp)), VK_SUCCESS);
    VkFramebufferCreateInfo fci = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = (VkRenderPass)GP(g64(grp)),
        .attachmentCount = 1,
        .pAttachments = GP(gva),
        .width = 16,
        .height = 16,
        .layers = 1,
    };
    uint64_t gfb = galloc(8);
    CHECK_EQ(VKR(G("vkCreateFramebuffer", dev, gput(&fci, sizeof fci), 0, gfb)), VK_SUCCESS);
    uint64_t gq = galloc(8);
    G("vkGetDeviceQueue", dev, 0, 0, gq);
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    uint64_t gpool = galloc(8);
    CHECK_EQ(VKR(G("vkCreateCommandPool", dev, gput(&pci, sizeof pci), 0, gpool)), VK_SUCCESS);
    VkCommandBufferAllocateInfo cai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = (VkCommandPool)GP(g64(gpool)),
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    uint64_t gcb = galloc(8);
    CHECK_EQ(VKR(G("vkAllocateCommandBuffers", dev, gput(&cai, sizeof cai), gcb)), VK_SUCCESS);
    uint64_t cb = g64(gcb);
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK_EQ(VKR(G("vkBeginCommandBuffer", cb, gput(&cbbi, sizeof cbbi))), VK_SUCCESS);
    VkClearValue cv = { .depthStencil = { 0.25f, 7 } };
    VkRenderPassBeginInfo rbi = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = (VkRenderPass)GP(g64(grp)),
        .framebuffer = (VkFramebuffer)GP(g64(gfb)),
        .renderArea = { { 0, 0 }, { 16, 16 } },
        .clearValueCount = 1,
        .pClearValues = GP(gput(&cv, sizeof cv)),
    };
    G("vkCmdBeginRenderPass", cb, gput(&rbi, sizeof rbi), VK_SUBPASS_CONTENTS_INLINE);
    G("vkCmdEndRenderPass", cb);
    CHECK_EQ(VKR(G("vkEndCommandBuffer", cb)), VK_SUCCESS);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = GP(gcb) };
    CHECK_EQ(VKR(G("vkQueueSubmit", g64(gq), 1, gput(&si, sizeof si), 0)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkQueueWaitIdle", g64(gq))), VK_SUCCESS);

    G("vkDestroyCommandPool", dev, g64(gpool), 0);
    G("vkDestroyFramebuffer", dev, g64(gfb), 0);
    G("vkDestroyRenderPass", dev, g64(grp), 0);
    G("vkDestroyImageView", dev, g64(gva), 0);
    G("vkDestroyImageView", dev, g64(gv), 0);
    G("vkDestroyImage", dev, img, 0);
    G("vkFreeMemory", dev, imem, 0);
    finish(dev);
}

/**
 * @brief Transfer commands the guest records inside a render pass run with
 * the host pass ended around them, and the pass resumes with what was drawn:
 * a fill inside a pass that cleared its attachment leaves both the fill and
 * the clear color, and a draw-time command resumes the pass.
 */
TEST(vk_transfer_inside_a_render_pass_splits_the_pass)
{
    CHECK_EQ(boot(NULL), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pd = 0;
    CHECK(physical_devices(&pd, 1) == 1);
    uint32_t qf = queue_family(pd, VK_QUEUE_GRAPHICS_BIT);
    uint64_t dev = make_device(pd, qf, NULL, 0);
    CHECK(dev != 0);
    enum { N = 8 };
    mapped_buf fill, rb;
    CHECK_EQ(make_mapped(pd, dev, 256, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &fill), 0);
    CHECK_EQ(make_mapped(pd, dev, N * N * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb), 0);
    VkImageCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                              .extent = { N, N, 1 }, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                              .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
    uint64_t gi = galloc(8);
    CHECK_EQ(VKR(G("vkCreateImage", dev, gput(&ici, sizeof ici), 0, gi)), VK_SUCCESS);
    uint64_t img = g64(gi);
    VkMemoryRequirements req;
    uint64_t imem = bind_image(pd, dev, img, &req);
    CHECK(imem != 0);
    VkImageViewCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = (VkImage)GP(img), .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                  .format = VK_FORMAT_R8G8B8A8_UNORM, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    uint64_t gv = galloc(8);
    CHECK_EQ(VKR(G("vkCreateImageView", dev, gput(&vci, sizeof vci), 0, gv)), VK_SUCCESS);
    VkAttachmentDescription a = { .format = VK_FORMAT_R8G8B8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                  .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                  .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                  .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL };
    VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = GP(gput(&ref, sizeof ref)) };
    VkRenderPassCreateInfo rci = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1, .pAttachments = GP(gput(&a, sizeof a)),
                                   .subpassCount = 1, .pSubpasses = GP(gput(&sub, sizeof sub)) };
    uint64_t grp = galloc(8);
    CHECK_EQ(VKR(G("vkCreateRenderPass", dev, gput(&rci, sizeof rci), 0, grp)), VK_SUCCESS);
    VkFramebufferCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = (VkRenderPass)GP(g64(grp)), .attachmentCount = 1,
                                    .pAttachments = GP(gv), .width = N, .height = N, .layers = 1 };
    uint64_t gfb = galloc(8);
    CHECK_EQ(VKR(G("vkCreateFramebuffer", dev, gput(&fci, sizeof fci), 0, gfb)), VK_SUCCESS);
    uint64_t gq = galloc(8);
    G("vkGetDeviceQueue", dev, qf, 0, gq);
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qf };
    uint64_t gpool = galloc(8);
    CHECK_EQ(VKR(G("vkCreateCommandPool", dev, gput(&pci, sizeof pci), 0, gpool)), VK_SUCCESS);
    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = (VkCommandPool)GP(g64(gpool)),
                                        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    uint64_t gcb = galloc(8);
    CHECK_EQ(VKR(G("vkAllocateCommandBuffers", dev, gput(&cai, sizeof cai), gcb)), VK_SUCCESS);
    uint64_t cb = g64(gcb);
    vkf_obj *o = vkf_obj_of(cb, VKG_KIND_VkCommandBuffer);
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK_EQ(VKR(G("vkBeginCommandBuffer", cb, gput(&cbbi, sizeof cbbi))), VK_SUCCESS);
    VkClearValue cv = { .color = { .float32 = { 1.0f, 0.0f, 0.0f, 1.0f } } };
    VkRenderPassBeginInfo rbi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = (VkRenderPass)GP(g64(grp)),
                                  .framebuffer = (VkFramebuffer)GP(g64(gfb)), .renderArea = { { 0, 0 }, { N, N } }, .clearValueCount = 1,
                                  .pClearValues = GP(gput(&cv, sizeof cv)) };
    G("vkCmdBeginRenderPass", cb, gput(&rbi, sizeof rbi), VK_SUBPASS_CONTENTS_INLINE);
    CHECK(o->split.in_pass && !o->split.ended);
    G("vkCmdFillBuffer", cb, fill.buf, 0, 256, 0x5a5a5a5au);
    CHECK(o->split.ended);
    VkClearAttachment ca = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .colorAttachment = 0, .clearValue = { .color = { .float32 = { 0.0f, 0.0f, 1.0f, 1.0f } } } };
    VkClearRect cr = { .rect = { { 0, 0 }, { N / 2, N } }, .baseArrayLayer = 0, .layerCount = 1 };
    G("vkCmdClearAttachments", cb, 1, gput(&ca, sizeof ca), 1, gput(&cr, sizeof cr));
    CHECK(o->split.in_pass && !o->split.ended);
    G("vkCmdUpdateBuffer", cb, fill.buf, 8, 4, gput(&(uint32_t){ 0x11223344u }, 4));
    CHECK(o->split.ended);
    G("vkCmdEndRenderPass", cb);
    CHECK(!o->split.in_pass && !o->split.ended);
    VkBufferImageCopy bic = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { N, N, 1 } };
    G("vkCmdCopyImageToBuffer", cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.buf, 1, gput(&bic, sizeof bic));
    CHECK_EQ(VKR(G("vkEndCommandBuffer", cb)), VK_SUCCESS);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = GP(gcb) };
    CHECK_EQ(VKR(G("vkQueueSubmit", g64(gq), 1, gput(&si, sizeof si), 0)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkQueueWaitIdle", g64(gq))), VK_SUCCESS);
    CHECK_EQ(g32(fill.ptr + 8), 0x11223344u);
    CHECK_EQ(g32(fill.ptr + 4), 0x5a5a5a5au);
    CHECK_EQ(g32(rb.ptr), 0xffff0000u);
    CHECK_EQ(g32(rb.ptr + 4 * (N - 1)), 0xff0000ffu);

    G("vkDestroyCommandPool", dev, g64(gpool), 0);
    G("vkDestroyBuffer", dev, fill.buf, 0);
    G("vkFreeMemory", dev, fill.mem, 0);
    G("vkDestroyBuffer", dev, rb.buf, 0);
    G("vkFreeMemory", dev, rb.mem, 0);
    G("vkDestroyFramebuffer", dev, g64(gfb), 0);
    G("vkDestroyRenderPass", dev, g64(grp), 0);
    G("vkDestroyImageView", dev, g64(gv), 0);
    G("vkDestroyImage", dev, img, 0);
    G("vkFreeMemory", dev, imem, 0);
    finish(dev);
}

static unsigned g_unready_upload_submits;

static VkResult count_unready_submit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence fence)
{
    (void)q;
    (void)n;
    (void)si;
    (void)fence;
    g_unready_upload_submits++;
    return VK_SUCCESS;
}

static VkResult count_unready_submit2(VkQueue q, uint32_t n, const VkSubmitInfo2 *si, VkFence fence)
{
    (void)q;
    (void)n;
    (void)si;
    (void)fence;
    g_unready_upload_submits++;
    return VK_SUCCESS;
}

static VkResult fail_upload_map(VkDevice dev, VkDeviceMemory memory, VkDeviceSize offset, VkDeviceSize size,
                                VkMemoryMapFlags flags, void **out)
{
    (void)dev;
    (void)memory;
    (void)offset;
    (void)size;
    (void)flags;
    (void)out;
    return VK_ERROR_MEMORY_MAP_FAILED;
}

static void check_unready_uploads(uint64_t dev, uint64_t queue, uint64_t gcb, const mapped_buf *upload, uint64_t size)
{
    vkf_obj *obj = vkf_obj_of(dev, VKG_KIND_VkDevice);
    CHECK(obj && VKF_FN(obj->fns, vkQueueSubmit2));
    VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    uint64_t gs = galloc(8);
    CHECK_EQ(VKR(G("vkCreateSemaphore", dev, gput(&sci, sizeof sci), 0, gs)), VK_SUCCESS);
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = GP(gcb),
                        .waitSemaphoreCount = 1, .pWaitSemaphores = GP(gs), .pWaitDstStageMask = GP(gput(&stage, sizeof stage)) };
    VkSemaphoreSubmitInfo wait2 = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = GP(g64(gs)),
                                    .stageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT };
    VkCommandBufferSubmitInfo cb2 = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = GP(g64(gcb)),
                                     .deviceMask = 1 };
    VkSubmitInfo2 si2 = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1,
                         .pCommandBufferInfos = GP(gput(&cb2, sizeof cb2)), .waitSemaphoreInfoCount = 1,
                         .pWaitSemaphoreInfos = GP(gput(&wait2, sizeof wait2)) };
    PFN_vkQueueSubmit submit = VKF_FN(obj->fns, vkQueueSubmit);
    PFN_vkQueueSubmit2 submit2 = VKF_FN(obj->fns, vkQueueSubmit2);
    PFN_vkMapMemory map = VKF_FN(obj->fns, vkMapMemory);
    obj->fns->f[VKG_vkQueueSubmit] = (void (*)(void))count_unready_submit;
    obj->fns->f[VKG_vkQueueSubmit2] = (void (*)(void))count_unready_submit2;
    g_unready_upload_submits = 0;
    si.waitSemaphoreCount = 0;
    si2.waitSemaphoreInfoCount = 0;
    G("vkUnmapMemory", dev, upload->mem);
    obj->fns->f[VKG_vkMapMemory] = (void (*)(void))fail_upload_map;
    int32_t map_status = VKR(G("vkQueueSubmit", queue, 1, gput(&si, sizeof si), 0));
    int32_t map_status2 = VKR(G("vkQueueSubmit2", queue, 1, gput(&si2, sizeof si2), 0));
    obj->fns->f[VKG_vkMapMemory] = (void (*)(void))map;
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                               .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    uint64_t alias = galloc(8);
    CHECK_EQ(VKR(G("vkCreateBuffer", dev, gput(&bci, sizeof bci), 0, alias)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkBindBufferMemory", dev, g64(alias), upload->mem, 0)), VK_SUCCESS);
    int32_t alias_status = VKR(G("vkQueueSubmit", queue, 1, gput(&si, sizeof si), 0));
    si.waitSemaphoreCount = 1;
    si2.waitSemaphoreInfoCount = 1;
    int32_t wait_status = VKR(G("vkQueueSubmit", queue, 1, gput(&si, sizeof si), 0));
    int32_t wait_status2 = VKR(G("vkQueueSubmit2", queue, 1, gput(&si2, sizeof si2), 0));
    obj->fns->f[VKG_vkQueueSubmit] = (void (*)(void))submit;
    obj->fns->f[VKG_vkQueueSubmit2] = (void (*)(void))submit2;
    G("vkDestroyBuffer", dev, g64(alias), 0);
    G("vkDestroySemaphore", dev, g64(gs), 0);
    t_note("  upload preparation: submit wait=%d, submit2 wait=%d, submit map=%d, submit2 map=%d, overlap=%d, forwarded=%u\n",
            wait_status, wait_status2, map_status, map_status2, alias_status, g_unready_upload_submits);
    CHECK_EQ(wait_status, VK_ERROR_FEATURE_NOT_PRESENT);
    CHECK_EQ(wait_status2, VK_ERROR_FEATURE_NOT_PRESENT);
    CHECK_EQ(map_status, VK_ERROR_MEMORY_MAP_FAILED);
    CHECK_EQ(map_status2, VK_ERROR_MEMORY_MAP_FAILED);
    CHECK_EQ(alias_status, VK_ERROR_FEATURE_NOT_PRESENT);
    CHECK_EQ(g_unready_upload_submits, 0);
}

/**
 * @brief On a host without 24-bit depth, a buffer-to-image copy of the depth
 * aspect of a D24S8 image (24-bit words, written after the copy is
 * recorded) lands as their D32 float values, and a stencil copy lands as is.
 */
TEST(vk_d24_depth_upload_on_d32_is_converted)
{
    setenv(RL_VK_MAP_ENV, "shadow", 1);
    void *real = rl_hostlib_vulkan_gipa();
    memcpy(&g_real_gipa, &real, sizeof real);
    void *(*fg)(void *, const char *) = no_d24_gipa;
    void *gipa;
    memcpy(&gipa, &fg, sizeof gipa);
    CHECK_EQ(boot_with(NULL, gipa), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pd = 0;
    CHECK(physical_devices(&pd, 1) == 1);
    uint64_t dev = make_device(pd, queue_family(pd, 0), NULL, 0);
    CHECK(dev != 0);
    CHECK(vkf_obj_of(dev, VKG_KIND_VkDevice)->dev->depth24);
    enum { N = 4 };
    mapped_buf up, rb;
    CHECK_EQ(make_mapped(pd, dev, N * N * 5, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &up), 0);
    CHECK_EQ(make_mapped(pd, dev, N * N * 5, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb), 0);
    VkImageCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_D24_UNORM_S8_UINT,
                              .extent = { N, N, 1 }, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                              .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    uint64_t gi = galloc(8);
    CHECK_EQ(create_host_inspectable_image(dev, &ici, gi), VK_SUCCESS);
    uint64_t img = g64(gi);
    VkMemoryRequirements req;
    uint64_t imem = bind_image(pd, dev, img, &req);
    CHECK(imem != 0);
    uint64_t gq = galloc(8);
    G("vkGetDeviceQueue", dev, 0, 0, gq);
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    uint64_t gpool = galloc(8);
    CHECK_EQ(VKR(G("vkCreateCommandPool", dev, gput(&pci, sizeof pci), 0, gpool)), VK_SUCCESS);
    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = (VkCommandPool)GP(g64(gpool)),
                                        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    uint64_t gcb = galloc(8);
    CHECK_EQ(VKR(G("vkAllocateCommandBuffers", dev, gput(&cai, sizeof cai), gcb)), VK_SUCCESS);
    uint64_t cb = g64(gcb);
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK_EQ(VKR(G("vkBeginCommandBuffer", cb, gput(&cbbi, sizeof cbbi))), VK_SUCCESS);
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .image = (VkImage)GP(img),
                                .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1 } };
    G("vkCmdPipelineBarrier", cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 1, gput(&ib, sizeof ib));
    VkBufferImageCopy r[2] = {
        { .bufferOffset = 0, .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 }, .imageExtent = { N, N, 1 } },
        { .bufferOffset = N * N * 4, .imageSubresource = { VK_IMAGE_ASPECT_STENCIL_BIT, 0, 0, 1 }, .imageExtent = { N, N, 1 } },
    };
    G("vkCmdCopyBufferToImage", cb, up.buf, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2, gput(r, sizeof r));
    ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    ib.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    G("vkCmdPipelineBarrier", cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 1, gput(&ib, sizeof ib));
    vkf_obj *o = vkf_obj_of(cb, VKG_KIND_VkCommandBuffer);
    ((PFN_vkCmdCopyImageToBuffer)o->fns->f[VKG_vkCmdCopyImageToBuffer])(o->host, (VkImage)GP(img), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                                        (VkBuffer)GP(rb.buf), 2, r);
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    G("vkCmdPipelineBarrier", cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, gput(&mb, sizeof mb), 0, 0, 0, 0);
    CHECK_EQ(VKR(G("vkEndCommandBuffer", cb)), VK_SUCCESS);
    uint32_t want[N * N];
    for (uint32_t i = 0; i < N * N; i++) {
        uint32_t v = (i * 1048573u + 7u) & 0xFFFFFFu;
        if (i == 0)
            v = 0xFFFFFF;
        if (i == 1)
            v = 0;
        want[i] = v;
        uint32_t word = v | 0xAB000000u;
        memcpy(g_mem + up.ptr + i * 4, &word, 4);
        g_mem[up.ptr + N * N * 4 + i] = (uint8_t)(i * 13);
    }
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = GP(gcb) };
    CHECK_EQ(VKR(G("vkQueueSubmit", g64(gq), 1, gput(&si, sizeof si), 0)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkQueueWaitIdle", g64(gq))), VK_SUCCESS);
    unsigned bad = 0;
    for (uint32_t i = 0; i < N * N; i++) {
        float got;
        memcpy(&got, g_mem + rb.ptr + i * 4, 4);
        float exp = (float)((double)want[i] / 16777215.0);
        bad += got != exp;
        bad += g_mem[rb.ptr + N * N * 4 + i] != (uint8_t)(i * 13);
    }
    float one;
    memcpy(&one, g_mem + rb.ptr, 4);
    t_note("  %u of %u texels differ; 0xffffff reads %.9g\n", bad, 2 * N * N, one);
    CHECK_EQ(bad, 0);
    check_unready_uploads(dev, g64(gq), gcb, &up, N * N * 5);
    G("vkDestroyCommandPool", dev, g64(gpool), 0);
    G("vkDestroyImage", dev, img, 0);
    G("vkFreeMemory", dev, imem, 0);
    G("vkDestroyBuffer", dev, up.buf, 0);
    G("vkFreeMemory", dev, up.mem, 0);
    G("vkDestroyBuffer", dev, rb.buf, 0);
    G("vkFreeMemory", dev, rb.mem, 0);
    finish(dev);
}

/**
 * @brief SPIR-V (glslc -O) of a vertex shader that draws a triangle over the
 * whole viewport at depth 0.1:
 *
 *   void main() { vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2); gl_Position = vec4(p * 2.0 - 1.0, 0.1, 1.0); }
 */
static const uint32_t g_tri_vert[] = {
    0x07230203, 0x00010300, 0x000d000b, 0x0000002c, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0007000f, 0x00000000, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000c, 0x0000001d, 0x00040047,
    0x0000000c, 0x0000000b, 0x0000002a, 0x00030047, 0x0000001b, 0x00000002, 0x00050048, 0x0000001b,
    0x00000000, 0x0000000b, 0x00000000, 0x00050048, 0x0000001b, 0x00000001, 0x0000000b, 0x00000001,
    0x00050048, 0x0000001b, 0x00000002, 0x0000000b, 0x00000003, 0x00050048, 0x0000001b, 0x00000003,
    0x0000000b, 0x00000004, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016,
    0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000002, 0x00040015, 0x0000000a,
    0x00000020, 0x00000001, 0x00040020, 0x0000000b, 0x00000001, 0x0000000a, 0x0004003b, 0x0000000b,
    0x0000000c, 0x00000001, 0x0004002b, 0x0000000a, 0x0000000e, 0x00000001, 0x0004002b, 0x0000000a,
    0x00000010, 0x00000002, 0x00040017, 0x00000017, 0x00000006, 0x00000004, 0x00040015, 0x00000018,
    0x00000020, 0x00000000, 0x0004002b, 0x00000018, 0x00000019, 0x00000001, 0x0004001c, 0x0000001a,
    0x00000006, 0x00000019, 0x0006001e, 0x0000001b, 0x00000017, 0x00000006, 0x0000001a, 0x0000001a,
    0x00040020, 0x0000001c, 0x00000003, 0x0000001b, 0x0004003b, 0x0000001c, 0x0000001d, 0x00000003,
    0x0004002b, 0x0000000a, 0x0000001e, 0x00000000, 0x0004002b, 0x00000006, 0x00000020, 0x40000000,
    0x0004002b, 0x00000006, 0x00000022, 0x3f800000, 0x0004002b, 0x00000006, 0x00000025, 0x3dcccccd,
    0x00040020, 0x00000029, 0x00000003, 0x00000017, 0x0005002c, 0x00000007, 0x0000002b, 0x00000022,
    0x00000022, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
    0x0004003d, 0x0000000a, 0x0000000d, 0x0000000c, 0x000500c4, 0x0000000a, 0x0000000f, 0x0000000d,
    0x0000000e, 0x000500c7, 0x0000000a, 0x00000011, 0x0000000f, 0x00000010, 0x0004006f, 0x00000006,
    0x00000012, 0x00000011, 0x000500c7, 0x0000000a, 0x00000014, 0x0000000d, 0x00000010, 0x0004006f,
    0x00000006, 0x00000015, 0x00000014, 0x00050050, 0x00000007, 0x00000016, 0x00000012, 0x00000015,
    0x0005008e, 0x00000007, 0x00000021, 0x00000016, 0x00000020, 0x00050083, 0x00000007, 0x00000024,
    0x00000021, 0x0000002b, 0x00050051, 0x00000006, 0x00000026, 0x00000024, 0x00000000, 0x00050051,
    0x00000006, 0x00000027, 0x00000024, 0x00000001, 0x00070050, 0x00000017, 0x00000028, 0x00000026,
    0x00000027, 0x00000025, 0x00000022, 0x00050041, 0x00000029, 0x0000002a, 0x0000001d, 0x0000001e,
    0x0003003e, 0x0000002a, 0x00000028, 0x000100fd, 0x00010038,
};

/** @brief Makes *out a depth-only pipeline for pass that draws g_tri_vert with a constant depth bias of 1000, static or dynamic. */
static void bias_pipeline(uint64_t dev, uint64_t pass, uint64_t layout, uint64_t module, bool dynamic, uint64_t *out)
{
    VkPipelineShaderStageCreateInfo st = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
                                           .module = (VkShaderModule)GP(module), .pName = GP(gstr("main")) };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                  .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkViewport vp = { 0, 0, 16, 16, 0, 1 };
    VkRect2D sc = { { 0, 0 }, { 16, 16 } };
    VkPipelineViewportStateCreateInfo vs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1,
                                             .pViewports = GP(gput(&vp, sizeof vp)), .scissorCount = 1, .pScissors = GP(gput(&sc, sizeof sc)) };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                  .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
                                                  .depthBiasEnable = VK_TRUE, .depthBiasConstantFactor = dynamic ? 0.0f : 1000.0f,
                                                  .lineWidth = 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineDepthStencilStateCreateInfo ds = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
                                                 .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_ALWAYS };
    VkDynamicState dyn = VK_DYNAMIC_STATE_DEPTH_BIAS;
    VkPipelineDynamicStateCreateInfo dy = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 1,
                                            .pDynamicStates = GP(gput(&dyn, sizeof dyn)) };
    VkGraphicsPipelineCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 1,
        .pStages = GP(gput(&st, sizeof st)),
        .pVertexInputState = GP(gput(&vi, sizeof vi)),
        .pInputAssemblyState = GP(gput(&ia, sizeof ia)),
        .pViewportState = GP(gput(&vs, sizeof vs)),
        .pRasterizationState = GP(gput(&rs, sizeof rs)),
        .pMultisampleState = GP(gput(&ms, sizeof ms)),
        .pDepthStencilState = GP(gput(&ds, sizeof ds)),
        .pDynamicState = dynamic ? GP(gput(&dy, sizeof dy)) : NULL,
        .layout = (VkPipelineLayout)GP(layout),
        .renderPass = (VkRenderPass)GP(pass),
    };
    uint64_t gp = galloc(8);
    CHECK_EQ(VKR(G("vkCreateGraphicsPipelines", dev, 0, 1, gput(&ci, sizeof ci), 0, gp)), VK_SUCCESS);
    *out = g64(gp);
}

/**
 * @brief On a host without 24-bit depth, a constant depth bias of 1000 on a
 * D24S8 attachment moves depth 0.1 by 1000 x 2^-24, as on the console, in a
 * pipeline with static bias and in one with vkCmdSetDepthBias. A D32
 * attachment's own unit at 0.1 is 2^-27, eight times smaller. The host
 * depth (D32 float) is read back on the host side.
 */
TEST(vk_d24_depth_bias_on_d32_is_in_d24_units)
{
    void *real = rl_hostlib_vulkan_gipa();
    memcpy(&g_real_gipa, &real, sizeof real);
    void *(*fg)(void *, const char *) = no_d24_gipa;
    void *gipa;
    memcpy(&gipa, &fg, sizeof gipa);
    CHECK_EQ(boot_with(NULL, gipa), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pd = 0;
    CHECK(physical_devices(&pd, 1) == 1);
    uint64_t dev = make_device(pd, queue_family(pd, 0), NULL, 0);
    CHECK(dev != 0);
    vkf_dev *d = vkf_obj_of(dev, VKG_KIND_VkDevice)->dev;
    CHECK(d->depth24);
    if (!T_NEED_FEATURE("exact float depth bias", d->bias_float)) {
        finish(dev);
        return;
    }
    mapped_buf rb;
    CHECK_EQ(make_mapped(pd, dev, 2 * 16 * 16 * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb), 0);
    VkAttachmentDescription a = {
        .format = VK_FORMAT_D24_UNORM_S8_UINT,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
    };
    VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .pDepthStencilAttachment = GP(gput(&ref, sizeof ref)) };
    VkSubpassDependency dep = { .srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
                                .srcStageMask = VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
                                .srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT };
    VkRenderPassCreateInfo rci = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1, .pAttachments = GP(gput(&a, sizeof a)),
                                   .subpassCount = 1, .pSubpasses = GP(gput(&sub, sizeof sub)), .dependencyCount = 1,
                                   .pDependencies = GP(gput(&dep, sizeof dep)) };
    uint64_t grp = galloc(8);
    CHECK_EQ(VKR(G("vkCreateRenderPass", dev, gput(&rci, sizeof rci), 0, grp)), VK_SUCCESS);
    uint64_t pass = g64(grp);
    VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    uint64_t gpl = galloc(8);
    CHECK_EQ(VKR(G("vkCreatePipelineLayout", dev, gput(&plci, sizeof plci), 0, gpl)), VK_SUCCESS);
    VkShaderModuleCreateInfo smci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof g_tri_vert,
                                      .pCode = GP(gput(g_tri_vert, sizeof g_tri_vert)) };
    uint64_t gsm = galloc(8);
    CHECK_EQ(VKR(G("vkCreateShaderModule", dev, gput(&smci, sizeof smci), 0, gsm)), VK_SUCCESS);
    uint64_t pipe[2] = { 0, 0 };
    bias_pipeline(dev, pass, g64(gpl), g64(gsm), false, &pipe[0]);
    bias_pipeline(dev, pass, g64(gpl), g64(gsm), true, &pipe[1]);
    uint64_t img[2], imem[2], view[2], fb[2];
    for (int i = 0; i < 2; i++) {
        VkImageCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_D24_UNORM_S8_UINT,
                                  .extent = { 16, 16, 1 }, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                  .tiling = VK_IMAGE_TILING_OPTIMAL,
                                  .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT };
        uint64_t gi = galloc(8);
        CHECK_EQ(create_host_inspectable_image(dev, &ici, gi), VK_SUCCESS);
        img[i] = g64(gi);
        VkMemoryRequirements req;
        imem[i] = bind_image(pd, dev, img[i], &req);
        CHECK(imem[i] != 0);
        VkImageViewCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = (VkImage)GP(img[i]),
                                      .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_D24_UNORM_S8_UINT,
                                      .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1 } };
        uint64_t gv = galloc(8);
        CHECK_EQ(VKR(G("vkCreateImageView", dev, gput(&vci, sizeof vci), 0, gv)), VK_SUCCESS);
        view[i] = g64(gv);
        VkFramebufferCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = (VkRenderPass)GP(pass),
                                        .attachmentCount = 1, .pAttachments = GP(gv), .width = 16, .height = 16, .layers = 1 };
        uint64_t gfb = galloc(8);
        CHECK_EQ(VKR(G("vkCreateFramebuffer", dev, gput(&fci, sizeof fci), 0, gfb)), VK_SUCCESS);
        fb[i] = g64(gfb);
    }
    uint64_t gq = galloc(8);
    G("vkGetDeviceQueue", dev, 0, 0, gq);
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    uint64_t gpool = galloc(8);
    CHECK_EQ(VKR(G("vkCreateCommandPool", dev, gput(&pci, sizeof pci), 0, gpool)), VK_SUCCESS);
    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = (VkCommandPool)GP(g64(gpool)),
                                        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    uint64_t gcb = galloc(8);
    CHECK_EQ(VKR(G("vkAllocateCommandBuffers", dev, gput(&cai, sizeof cai), gcb)), VK_SUCCESS);
    uint64_t cb = g64(gcb);
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK_EQ(VKR(G("vkBeginCommandBuffer", cb, gput(&cbbi, sizeof cbbi))), VK_SUCCESS);
    float zero = 0.0f, k1000 = 1000.0f;
    uint32_t zbits, kbits;
    memcpy(&zbits, &zero, 4);
    memcpy(&kbits, &k1000, 4);
    g_c->v[0].s[0] = kbits;
    g_c->v[1].s[0] = zbits;
    g_c->v[2].s[0] = zbits;
    G("vkCmdSetDepthBias", cb);
    for (int i = 0; i < 2; i++) {
        VkClearValue cv = { .depthStencil = { 1.0f, 0 } };
        VkRenderPassBeginInfo rbi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = (VkRenderPass)GP(pass),
                                      .framebuffer = (VkFramebuffer)GP(fb[i]), .renderArea = { { 0, 0 }, { 16, 16 } },
                                      .clearValueCount = 1, .pClearValues = GP(gput(&cv, sizeof cv)) };
        G("vkCmdBeginRenderPass", cb, gput(&rbi, sizeof rbi), VK_SUBPASS_CONTENTS_INLINE);
        G("vkCmdBindPipeline", cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe[i]);
        G("vkCmdDraw", cb, 3, 1, 0, 0);
        G("vkCmdEndRenderPass", cb);
        vkf_obj *o = vkf_obj_of(cb, VKG_KIND_VkCommandBuffer);
        VkBufferImageCopy r = { .bufferOffset = (VkDeviceSize)i * 16 * 16 * 4, .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 },
                                .imageExtent = { 16, 16, 1 } };
        ((PFN_vkCmdCopyImageToBuffer)o->fns->f[VKG_vkCmdCopyImageToBuffer])(o->host, (VkImage)GP(img[i]), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                                            (VkBuffer)GP(rb.buf), 1, &r);
    }
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    G("vkCmdPipelineBarrier", cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, gput(&mb, sizeof mb), 0, 0, 0, 0);
    CHECK_EQ(VKR(G("vkEndCommandBuffer", cb)), VK_SUCCESS);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = GP(gcb) };
    CHECK_EQ(VKR(G("vkQueueSubmit", g64(gq), 1, gput(&si, sizeof si), 0)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkQueueWaitIdle", g64(gq))), VK_SUCCESS);
    const float want = 0.1f + 1000.0f / 16777216.0f;
    for (int i = 0; i < 2; i++) {
        float got;
        memcpy(&got, g_mem + rb.ptr + (uint64_t)i * 16 * 16 * 4 + (8 * 16 + 8) * 4, 4);
        t_note("  %s bias: depth %.9f, want %.9f (0.1 + 1000 x 2^-24), D32's own unit gives %.9f\n", i ? "dynamic" : "static", got, want,
                0.1f + 1000.0f / 134217728.0f);
        CHECK(fabsf(got - want) < 4e-7f);
    }
    G("vkDestroyCommandPool", dev, g64(gpool), 0);
    for (int i = 0; i < 2; i++) {
        G("vkDestroyFramebuffer", dev, fb[i], 0);
        G("vkDestroyImageView", dev, view[i], 0);
        G("vkDestroyImage", dev, img[i], 0);
        G("vkFreeMemory", dev, imem[i], 0);
        G("vkDestroyPipeline", dev, pipe[i], 0);
    }
    G("vkDestroyShaderModule", dev, g64(gsm), 0);
    G("vkDestroyPipelineLayout", dev, g64(gpl), 0);
    G("vkDestroyRenderPass", dev, pass, 0);
    G("vkDestroyBuffer", dev, rb.buf, 0);
    G("vkFreeMemory", dev, rb.mem, 0);
    finish(dev);
}

/**
 * @brief SPIR-V (glslc -O) of a compute shader whose storage images declare
 * rg32f: binding 1 is read into the buffer at binding 2 and binding 0 gets
 * vec4(0.25, 0.75, 0.5, 1.0). A game's SMAA edge pass declares rg32f on an
 * R8G8B8A8_UNORM view the same way.
 *
 *   layout(binding = 0, rg32f) uniform image2D dst;
 *   layout(binding = 1, rg32f) uniform readonly image2D src;
 *   layout(binding = 2) buffer Out { vec4 loaded; };
 *   void main() { loaded = imageLoad(src, ivec2(0)); imageStore(dst, ivec2(0), vec4(0.25, 0.75, 0.5, 1.0)); }
 */
static const uint32_t g_rg32f_comp[] = {
    0x07230203, 0x00010300, 0x000d000b, 0x00000021, 0x00000000, 0x00020011, 0x00000001, 0x00020011,
    0x00000031, 0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
    0x00000000, 0x00000001, 0x0005000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x00060010,
    0x00000004, 0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00030047, 0x00000008, 0x00000002,
    0x00050048, 0x00000008, 0x00000000, 0x00000023, 0x00000000, 0x00040047, 0x0000000a, 0x00000021,
    0x00000002, 0x00040047, 0x0000000a, 0x00000022, 0x00000000, 0x00030047, 0x0000000f, 0x00000018,
    0x00040047, 0x0000000f, 0x00000021, 0x00000001, 0x00040047, 0x0000000f, 0x00000022, 0x00000000,
    0x00040047, 0x00000016, 0x00000021, 0x00000000, 0x00040047, 0x00000016, 0x00000022, 0x00000000,
    0x00040047, 0x00000020, 0x0000000b, 0x00000019, 0x00020013, 0x00000002, 0x00030021, 0x00000003,
    0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004,
    0x0003001e, 0x00000008, 0x00000007, 0x00040020, 0x00000009, 0x0000000c, 0x00000008, 0x0004003b,
    0x00000009, 0x0000000a, 0x0000000c, 0x00040015, 0x0000000b, 0x00000020, 0x00000001, 0x0004002b,
    0x0000000b, 0x0000000c, 0x00000000, 0x00090019, 0x0000000d, 0x00000006, 0x00000001, 0x00000000,
    0x00000000, 0x00000000, 0x00000002, 0x00000006, 0x00040020, 0x0000000e, 0x00000000, 0x0000000d,
    0x0004003b, 0x0000000e, 0x0000000f, 0x00000000, 0x00040017, 0x00000011, 0x0000000b, 0x00000002,
    0x0005002c, 0x00000011, 0x00000012, 0x0000000c, 0x0000000c, 0x00040020, 0x00000014, 0x0000000c,
    0x00000007, 0x0004003b, 0x0000000e, 0x00000016, 0x00000000, 0x0004002b, 0x00000006, 0x00000018,
    0x3e800000, 0x0004002b, 0x00000006, 0x00000019, 0x3f400000, 0x0004002b, 0x00000006, 0x0000001a,
    0x3f000000, 0x0004002b, 0x00000006, 0x0000001b, 0x3f800000, 0x0007002c, 0x00000007, 0x0000001c,
    0x00000018, 0x00000019, 0x0000001a, 0x0000001b, 0x00040015, 0x0000001d, 0x00000020, 0x00000000,
    0x00040017, 0x0000001e, 0x0000001d, 0x00000003, 0x0004002b, 0x0000001d, 0x0000001f, 0x00000001,
    0x0006002c, 0x0000001e, 0x00000020, 0x0000001f, 0x0000001f, 0x0000001f, 0x00050036, 0x00000002,
    0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0004003d, 0x0000000d, 0x00000010,
    0x0000000f, 0x00050062, 0x00000007, 0x00000013, 0x00000010, 0x00000012, 0x00050041, 0x00000014,
    0x00000015, 0x0000000a, 0x0000000c, 0x0003003e, 0x00000015, 0x00000013, 0x0004003d, 0x0000000d,
    0x00000017, 0x00000016, 0x00040063, 0x00000017, 0x00000012, 0x0000001c, 0x000100fd, 0x00010038,
};

/** @brief The format operands of the module's storage OpTypeImages and whether it declares both formatless capabilities. */
static void storage_formats(const uint32_t *w, size_t n, uint32_t *fmts, unsigned *nf, bool *caps)
{
    bool rd = false, wr = false;
    *nf = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xFFFF;
        if (op == 17)
            rd |= w[i + 1] == 55, wr |= w[i + 1] == 56;
        if (op == 25 && w[i + 7] == 2)
            fmts[(*nf)++] = w[i + 8];
    }
    *caps = rd && wr;
}

/**
 * @brief SPIR-V (glslc -O -x hlsl) of a compute shader that writes a float2
 * to an rg32f storage image, as DXC-style HLSL does:
 *
 *   RWTexture2D<float2> outputEdge : register(u0);
 *   [numthreads(1, 1, 1)] void main() { outputEdge[uint2(0, 0)] = float2(0.25, 0.75); }
 */
static const uint32_t g_rg2_comp[] = {
    0x07230203, 0x00010300, 0x000d000b, 0x0000001c, 0x00000000, 0x00020011, 0x00000001, 0x00020011,
    0x00000031, 0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
    0x00000000, 0x00000001, 0x0005000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x00060010,
    0x00000004, 0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00040047, 0x00000011, 0x00000021,
    0x00000000, 0x00040047, 0x00000011, 0x00000022, 0x00000000, 0x00020013, 0x00000002, 0x00030021,
    0x00000003, 0x00000002, 0x00030016, 0x00000008, 0x00000020, 0x00040017, 0x00000009, 0x00000008,
    0x00000002, 0x0004002b, 0x00000008, 0x0000000c, 0x3e800000, 0x0004002b, 0x00000008, 0x0000000d,
    0x3f400000, 0x0005002c, 0x00000009, 0x0000000e, 0x0000000c, 0x0000000d, 0x00090019, 0x0000000f,
    0x00000008, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000002, 0x00000006, 0x00040020,
    0x00000010, 0x00000000, 0x0000000f, 0x0004003b, 0x00000010, 0x00000011, 0x00000000, 0x00040015,
    0x00000013, 0x00000020, 0x00000000, 0x00040017, 0x00000014, 0x00000013, 0x00000002, 0x0004002b,
    0x00000013, 0x00000015, 0x00000000, 0x0005002c, 0x00000014, 0x00000016, 0x00000015, 0x00000015,
    0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0004003d,
    0x0000000f, 0x0000001b, 0x00000011, 0x00040063, 0x0000001b, 0x00000016, 0x0000000e, 0x000100fd,
    0x00010038,
};

/** @brief The device's policy picks the repairs: a dead storage buffer goes on a device that asks for it, the FP8 matrix conversion always goes, K padding follows the advertised K, and a policy with nothing to do leaves the module. */
TEST(vk_spirv_repair_follows_the_device_policy)
{
    vkf_dev d;
    memset(&d, 0, sizeof d);
    size_t n = 0;
    CHECK(vkf_spirv_repair(&d, spvfix_dead, sizeof spvfix_dead / 4, &n) == NULL);
    d.spv_fix.strip_dead_ssbos = true;
    uint32_t *m = vkf_spirv_repair(&d, spvfix_dead, sizeof spvfix_dead / 4, &n);
    CHECK(m != NULL);
    CHECK(n < sizeof spvfix_dead / 4);
    free(m);
    CHECK(vkf_spirv_repair(&d, spvfix_conv, sizeof spvfix_conv / 4, &n) == NULL);
    d.spv_fix.fix_coop_convert = true;
    m = vkf_spirv_repair(&d, spvfix_conv, sizeof spvfix_conv / 4, &n);
    CHECK(m != NULL);
    free(m);
    CHECK(vkf_spirv_repair(&d, spvfix_pad, sizeof spvfix_pad / 4, &n) == NULL);
    d.spv_fix.e4m3_k = 32;
    m = vkf_spirv_repair(&d, spvfix_pad, sizeof spvfix_pad / 4, &n);
    CHECK(m != NULL);
    free(m);
}

/** @brief The device's cooperative matrix properties give the padding K: none with a K16 E4M3 shape, 32 with only K32. */
TEST(vk_spirv_e4m3_k_reads_the_advertised_properties)
{
    enum { F32 = 1, E4M3 = 1000491002, SUBGROUP = 3 };
    vkf_coop_props p[2];
    memset(p, 0, sizeof p);
    for (int i = 0; i < 2; i++) {
        p[i] = (vkf_coop_props){ .m = 16, .n = 16, .k = 32, .a = E4M3, .b = E4M3, .c = F32, .result = F32, .scope = SUBGROUP };
    }
    CHECK_EQ(vkf_spirv_e4m3_k(p, 2), 32);
    p[1].k = 16;
    CHECK_EQ(vkf_spirv_e4m3_k(p, 2), 0);
    CHECK_EQ(vkf_spirv_e4m3_k(p, 0), 0);
}

/** @brief The rewrite gives the storage image type of the rg32f shader (both bindings share it) the Unknown format and adds the formatless capabilities; a module without storage images, and one that writes fewer components than four, are left alone. */
TEST(vk_spirv_storage_formats_become_unknown)
{
    size_t n = sizeof g_rg32f_comp / 4;
    static uint32_t out[sizeof g_rg32f_comp / 4 + 4];
    uint32_t f[8];
    unsigned nf;
    bool caps;
    storage_formats(g_rg32f_comp, n, f, &nf, &caps);
    CHECK_EQ(nf, 1);
    CHECK_EQ(f[0], 6);
    CHECK(!caps);
    size_t m = vkf_spirv_formatless(g_rg32f_comp, n, out);
    CHECK_EQ(m, n + 4);
    storage_formats(out, m, f, &nf, &caps);
    CHECK_EQ(nf, 1);
    CHECK_EQ(f[0], 0);
    CHECK(caps);
    static uint32_t again[sizeof g_rg32f_comp / 4 + 8];
    CHECK_EQ(vkf_spirv_formatless(out, m, again), 0);
    static uint32_t plain[sizeof vkf_overlay_frag / 4 + sizeof vkf_overlay_vert / 4 + 4];
    CHECK_EQ(vkf_spirv_formatless(vkf_overlay_frag, sizeof vkf_overlay_frag / 4, plain), 0);
    CHECK_EQ(vkf_spirv_formatless(vkf_overlay_vert, sizeof vkf_overlay_vert / 4, plain), 0);
    static uint32_t two[sizeof g_rg2_comp / 4 + 4];
    storage_formats(g_rg2_comp, sizeof g_rg2_comp / 4, f, &nf, &caps);
    CHECK_EQ(nf, 1);
    CHECK_EQ(f[0], 6);
    CHECK_EQ(vkf_spirv_formatless(g_rg2_comp, sizeof g_rg2_comp / 4, two), 0);
}

/** @brief A 1x1 R8G8B8A8_UNORM storage image, its memory and a view of the same format. */
static void storage_texel(uint64_t pd, uint64_t dev, uint64_t *image, uint64_t *mem, uint64_t *view)
{
    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .extent = { 1, 1, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
    };
    uint64_t gi = galloc(8);
    CHECK_EQ(VKR(G("vkCreateImage", dev, gput(&ici, sizeof ici), 0, gi)), VK_SUCCESS);
    *image = g64(gi);
    VkMemoryRequirements req;
    *mem = bind_image(pd, dev, *image, &req);
    CHECK(*mem != 0);
    VkImageViewCreateInfo vci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = (VkImage)GP(*image),
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    uint64_t gv = galloc(8);
    CHECK_EQ(VKR(G("vkCreateImageView", dev, gput(&vci, sizeof vci), 0, gv)), VK_SUCCESS);
    *view = g64(gv);
}

/**
 * @brief A storage image whose shader format (rg32f) is not its view's
 * (R8G8B8A8_UNORM) is stored and loaded in the view's format, all four
 * components, as on the console: Maxwell's formatted surface store and load
 * take the format from the surface descriptor, and the shader has none. A
 * host that took the shader's format instead would fail here.
 */
TEST(vk_storage_image_access_takes_the_views_format_not_the_shaders)
{
    CHECK_EQ(boot(NULL), 0);
    CHECK(make_instance(NULL, 0, 0) != 0);
    uint64_t pds[8];
    CHECK(physical_devices(pds, 8) > 0);
    uint64_t pd = pds[0];
    uint64_t dev = make_device(pd, queue_family(pd, 0), NULL, 0);
    CHECK(dev != 0);
    uint64_t gq = galloc(8);
    G("vkGetDeviceQueue", dev, 0, 0, gq);
    uint64_t queue = g64(gq);
    mapped_buf out;
    CHECK_EQ(make_mapped(pd, dev, 64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, &out), 0);
    memset(g_mem + out.ptr, 0, 64);
    uint64_t img[2], imem[2], view[2];
    storage_texel(pd, dev, &img[0], &imem[0], &view[0]);
    storage_texel(pd, dev, &img[1], &imem[1], &view[1]);

    VkDescriptorSetLayoutBinding b[3] = {
        { 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    VkDescriptorSetLayoutCreateInfo lci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 3,
        .pBindings = GP(gput(b, sizeof b)),
    };
    uint64_t gdsl = galloc(8);
    CHECK_EQ(VKR(G("vkCreateDescriptorSetLayout", dev, gput(&lci, sizeof lci), 0, gdsl)), VK_SUCCESS);
    VkPipelineLayoutCreateInfo plci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = GP(gdsl),
    };
    uint64_t gpl = galloc(8);
    CHECK_EQ(VKR(G("vkCreatePipelineLayout", dev, gput(&plci, sizeof plci), 0, gpl)), VK_SUCCESS);
    VkShaderModuleCreateInfo smci = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof g_rg32f_comp,
        .pCode = GP(gput(g_rg32f_comp, sizeof g_rg32f_comp)),
    };
    uint64_t gsm = galloc(8);
    CHECK_EQ(VKR(G("vkCreateShaderModule", dev, gput(&smci, sizeof smci), 0, gsm)), VK_SUCCESS);
    VkComputePipelineCreateInfo cpci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .module = (VkShaderModule)GP(g64(gsm)), .pName = GP(gstr("main")) },
        .layout = (VkPipelineLayout)GP(g64(gpl)),
    };
    uint64_t gpipe = galloc(8);
    CHECK_EQ(VKR(G("vkCreateComputePipelines", dev, 0, 1, gput(&cpci, sizeof cpci), 0, gpipe)), VK_SUCCESS);
    VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 } };
    VkDescriptorPoolCreateInfo dpci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1,
        .poolSizeCount = 2,
        .pPoolSizes = GP(gput(ps, sizeof ps)),
    };
    uint64_t gdp = galloc(8);
    CHECK_EQ(VKR(G("vkCreateDescriptorPool", dev, gput(&dpci, sizeof dpci), 0, gdp)), VK_SUCCESS);
    VkDescriptorSetAllocateInfo dsai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = (VkDescriptorPool)GP(g64(gdp)),
        .descriptorSetCount = 1,
        .pSetLayouts = GP(gdsl),
    };
    uint64_t gds = galloc(8);
    CHECK_EQ(VKR(G("vkAllocateDescriptorSets", dev, gput(&dsai, sizeof dsai), gds)), VK_SUCCESS);
    VkDescriptorImageInfo ii[2] = {
        { NULL, (VkImageView)GP(view[0]), VK_IMAGE_LAYOUT_GENERAL },
        { NULL, (VkImageView)GP(view[1]), VK_IMAGE_LAYOUT_GENERAL },
    };
    VkDescriptorBufferInfo bi = { (VkBuffer)GP(out.buf), 0, 64 };
    VkWriteDescriptorSet w[3] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = (VkDescriptorSet)GP(g64(gds)), .dstBinding = 0, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = GP(gput(&ii[0], sizeof ii[0])) },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = (VkDescriptorSet)GP(g64(gds)), .dstBinding = 1, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = GP(gput(&ii[1], sizeof ii[1])) },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = (VkDescriptorSet)GP(g64(gds)), .dstBinding = 2, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = GP(gput(&bi, sizeof bi)) },
    };
    G("vkUpdateDescriptorSets", dev, 3, gput(w, sizeof w), 0, 0);

    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    uint64_t gpool = galloc(8);
    CHECK_EQ(VKR(G("vkCreateCommandPool", dev, gput(&pci, sizeof pci), 0, gpool)), VK_SUCCESS);
    VkCommandBufferAllocateInfo cai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = (VkCommandPool)GP(g64(gpool)),
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    uint64_t gcb = galloc(8);
    CHECK_EQ(VKR(G("vkAllocateCommandBuffers", dev, gput(&cai, sizeof cai), gcb)), VK_SUCCESS);
    uint64_t cb = g64(gcb);
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK_EQ(VKR(G("vkBeginCommandBuffer", cb, gput(&cbbi, sizeof cbbi))), VK_SUCCESS);
    VkImageMemoryBarrier ib[2];
    for (int i = 0; i < 2; i++)
        ib[i] = (VkImageMemoryBarrier){ .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                        .image = (VkImage)GP(img[i]),
                                        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    G("vkCmdPipelineBarrier", cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 2, gput(ib, sizeof ib));
    VkClearColorValue c0 = { .float32 = { 0.1f, 0.2f, 0.3f, 0.4f } };
    VkClearColorValue c1 = { .float32 = { 0.2f, 0.4f, 0.6f, 0.8f } };
    VkImageSubresourceRange r = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    uint64_t gr = gput(&r, sizeof r);
    G("vkCmdClearColorImage", cb, img[0], VK_IMAGE_LAYOUT_GENERAL, gput(&c0, sizeof c0), 1, gr);
    G("vkCmdClearColorImage", cb, img[1], VK_IMAGE_LAYOUT_GENERAL, gput(&c1, sizeof c1), 1, gr);
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT };
    G("vkCmdPipelineBarrier", cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, gput(&mb, sizeof mb), 0, 0, 0, 0);
    G("vkCmdBindPipeline", cb, VK_PIPELINE_BIND_POINT_COMPUTE, g64(gpipe));
    G("vkCmdBindDescriptorSets", cb, VK_PIPELINE_BIND_POINT_COMPUTE, g64(gpl), 0, 1, gds, 0, 0);
    G("vkCmdDispatch", cb, 1, 1, 1);
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_HOST_READ_BIT;
    G("vkCmdPipelineBarrier", cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
      gput(&mb, sizeof mb), 0, 0, 0, 0);
    VkBufferImageCopy bic = { .bufferOffset = 32, .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { 1, 1, 1 } };
    G("vkCmdCopyImageToBuffer", cb, img[0], VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, gput(&bic, sizeof bic));
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    G("vkCmdPipelineBarrier", cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, gput(&mb, sizeof mb), 0, 0, 0, 0);
    CHECK_EQ(VKR(G("vkEndCommandBuffer", cb)), VK_SUCCESS);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = GP(gcb) };
    CHECK_EQ(VKR(G("vkQueueSubmit", queue, 1, gput(&si, sizeof si), 0)), VK_SUCCESS);
    CHECK_EQ(VKR(G("vkQueueWaitIdle", queue)), VK_SUCCESS);
    float loaded[4];
    memcpy(loaded, g_mem + out.ptr, sizeof loaded);
    const uint8_t *st = g_mem + out.ptr + 32;
    t_note("  stored %u %u %u %u, loaded %.4f %.4f %.4f %.4f\n", st[0], st[1], st[2], st[3], loaded[0], loaded[1], loaded[2],
            loaded[3]);
    CHECK(st[0] == 64 && st[1] == 191 && (st[2] == 127 || st[2] == 128) && st[3] == 255);
    for (int i = 0; i < 4; i++)
        CHECK(fabsf(loaded[i] - (float)(i + 1) * 0.2f) < 0.003f);

    G("vkDestroyCommandPool", dev, g64(gpool), 0);
    G("vkDestroyDescriptorPool", dev, g64(gdp), 0);
    G("vkDestroyPipeline", dev, g64(gpipe), 0);
    G("vkDestroyShaderModule", dev, g64(gsm), 0);
    G("vkDestroyPipelineLayout", dev, g64(gpl), 0);
    G("vkDestroyDescriptorSetLayout", dev, g64(gdsl), 0);
    for (int i = 0; i < 2; i++) {
        G("vkDestroyImageView", dev, view[i], 0);
        G("vkDestroyImage", dev, img[i], 0);
        G("vkFreeMemory", dev, imem[i], 0);
    }
    G("vkDestroyBuffer", dev, out.buf, 0);
    G("vkFreeMemory", dev, out.mem, 0);
    G("vkDestroyDevice", dev, 0);
    G("vkDestroyInstance", g_inst, 0);
}
