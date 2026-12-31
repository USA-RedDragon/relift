/**
 * @file test_vkacct.c
 * @brief Vulkan object accounting (vkacct.h) against a fake driver: the churn alarm names the creating function and
 * its rate, once; a load burst and slow churn raise no alarm but slow churn still shows per window; counts are exact;
 * the accounting's cost line is there; each device's own functions are called; RELIFT_VK_CHURN=0 wraps nothing.
 */
#include "runner.h"

#include "core.h"
#include "vkacct.h"
#include "vkdev.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(RL_NO_DEBUG_STUB)

typedef rlvk_proc void_fn;

static uint64_t next_handle = 0x1000;
static uint32_t calls_dev2;

static rlvk_result RLVK_CALL f_create(rlvk_handle d, const void *ci, const void *cb, rlvk_handle *o)
{
    (void)d, (void)ci, (void)cb;
    *o = next_handle += 16;
    return RLVK_SUCCESS;
}
static rlvk_result RLVK_CALL f_create2(rlvk_handle d, const void *ci, const void *cb, rlvk_handle *o)
{
    calls_dev2++;
    return f_create(d, ci, cb, o);
}
/** @brief ns the fake vkAllocateMemory spends (a driver's allocation cost). */
static uint64_t alloc_ns, fake_ns;
static uint64_t fake_clock(void) { return fake_ns++; }
static rlvk_result RLVK_CALL f_alloc(rlvk_handle d, const void *ci, const void *cb, rlvk_handle *o)
{
    fake_ns += alloc_ns;
    return f_create(d, ci, cb, o);
}
static void RLVK_CALL f_destroy(rlvk_handle d, rlvk_handle h, const void *cb) { (void)d, (void)h, (void)cb; }

static void_fn RLVK_CALL f_gdpa(rlvk_handle dev, const char *name)
{
    if (!strcmp(name, "vkAllocateMemory") && dev != 2)
        return (void_fn)f_alloc;
    if (!strcmp(name, "vkCreateImage") || !strcmp(name, "vkAllocateMemory") || !strcmp(name, "vkCreateBuffer"))
        return dev == 2 ? (void_fn)f_create2 : (void_fn)f_create;
    if (!strcmp(name, "vkDestroyImage") || !strcmp(name, "vkFreeMemory") || !strcmp(name, "vkDestroyBuffer"))
        return (void_fn)f_destroy;
    return NULL;
}

static void_fn RLVK_CALL f_gipa(rlvk_handle inst, const char *name)
{
    (void)inst;
    if (!strcmp(name, "vkGetDeviceProcAddr"))
        return (void_fn)f_gdpa;
    return NULL;
}

typedef __typeof__(((rlvk_dev *)0)->vkCreateBuffer) create_fn;
typedef void(RLVK_CALL *destroy_fn)(rlvk_handle, rlvk_handle, const void *);

static struct {
    __typeof__(((rlvk_dev *)0)->vkCreateImage) cimage;
    __typeof__(((rlvk_dev *)0)->vkAllocateMemory) alloc;
    create_fn cbuf;
    destroy_fn dimage, free, dbuf;
} V;

static char logbuf[1 << 16];
static size_t loglen;

static void tee(const char *msg)
{
    size_t n = strlen(msg);
    if (loglen + n + 2 < sizeof logbuf) {
        memcpy(logbuf + loglen, msg, n);
        loglen += n;
        logbuf[loglen++] = '\n';
        logbuf[loglen] = 0;
    }
}

static uint32_t count(const char *needle)
{
    uint32_t n = 0;
    for (const char *p = logbuf; (p = strstr(p, needle)); p++)
        n++;
    return n;
}

/** @brief Hooks a fresh accounting to the fake driver for device dev. */
static void setup(uint32_t window, rlvk_handle dev)
{
    fake_ns = 0;
    rl_vkacct_test_clock(fake_clock);
    rl_vkacct_test_reset(window);
    alloc_ns = 0;
    loglen = 0;
    logbuf[0] = 0;
    rl_vkacct_test_sink(tee);
    rlvk_gipa_fn gipa = (rlvk_gipa_fn)rl_vkacct_wrap_gipa((void *)(uintptr_t)f_gipa);
    rlvk_gipa_fn gdpa = (rlvk_gipa_fn)gipa(0, "vkGetDeviceProcAddr");
    V.cimage = (__typeof__(V.cimage))gdpa(dev, "vkCreateImage");
    V.alloc = (__typeof__(V.alloc))gdpa(dev, "vkAllocateMemory");
    V.cbuf = (create_fn)gdpa(dev, "vkCreateBuffer");
    V.dimage = (destroy_fn)gdpa(dev, "vkDestroyImage");
    V.free = (destroy_fn)gdpa(dev, "vkFreeMemory");
    V.dbuf = (destroy_fn)gdpa(dev, "vkDestroyBuffer");
}

static void done(void) { rl_vkacct_test_sink(NULL); rl_vkacct_test_clock(NULL); }

/** @brief The churning code the alarm must name: an image and its memory made and dropped. */
__attribute__((noinline)) static void churn_site(rlvk_handle dev)
{
    rlvk_image_create_info ii = { .extent = { 64, 32, 1 }, .mipLevels = 1, .arrayLayers = 1 };
    rlvk_memory_allocate_info mi = { .allocationSize = 8192 };
    rlvk_handle img = 0, mem = 0;
    V.cimage(dev, &ii, NULL, &img);
    V.alloc(dev, &mi, NULL, &mem);
    V.free(dev, mem, NULL);
    V.dimage(dev, img, NULL);
    __asm__ volatile("" ::: "memory");
}

static const rl_vkacct_site_stats *find(rl_vkacct_kind kind, rl_vkacct_site_stats *st)
{
    for (uint32_t i = 0; i < rl_vkacct_sites(); i++)
        if (rl_vkacct_site_get(i, st) && st->kind == kind)
            return st;
    return NULL;
}

#if __has_include(<vulkan/vulkan.h>)
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "vkacct_native.h"

static VkResult VKAPI_PTR make_image(VkDevice dev, const VkImageCreateInfo *ci, const VkAllocationCallbacks *cb,
                                     VkImage *out)
{
    if ((uintptr_t)dev != 7 || cb || !ci || !out)
        return VK_ERROR_DEVICE_LOST;
    *out = (VkImage)42;
    return VK_SUCCESS;
}

static bool dropped_image;
static void VKAPI_PTR drop_image(VkDevice dev, VkImage image, const VkAllocationCallbacks *cb)
{
    dropped_image = (uintptr_t)dev == 7 && image == (VkImage)42 && !cb;
}

static rlvk_proc RLVK_CALL native_lookup(rlvk_handle dev, const char *name)
{
    (void)dev;
    if (!strcmp(name, "vkGetDeviceProcAddr"))
        return (rlvk_proc)native_lookup;
    if (!strcmp(name, "vkCreateImage"))
        return (rlvk_proc)make_image;
    if (!strcmp(name, "vkDestroyImage"))
        return (rlvk_proc)drop_image;
    return NULL;
}

TEST(vkacct_native_image_keeps_site_and_lifetime)
{
    rl_vkacct_test_reset(60);
    rlvk_gipa_fn gipa = (rlvk_gipa_fn)rl_vkacct_wrap_gipa((void *)(uintptr_t)native_lookup);
    rlvk_gipa_fn gdpa = (rlvk_gipa_fn)gipa(0, "vkGetDeviceProcAddr");
    CHECK(gdpa && gdpa != native_lookup);
    CHECK(!rl_vkacct_native(gdpa(7, "vkUnknown")));
    CHECK(rl_vkacct_native((rlvk_proc)make_image) == (rlvk_proc)make_image);
    PFN_vkCreateImage make = (PFN_vkCreateImage)rl_vkacct_native(gdpa(7, "vkCreateImage"));
    PFN_vkDestroyImage drop = (PFN_vkDestroyImage)rl_vkacct_native(gdpa(7, "vkDestroyImage"));
    CHECK(make && make != make_image && drop && drop != drop_image);
    VkImageCreateInfo info = { .extent = { 4, 3, 2 }, .arrayLayers = 2 };
    VkImage image = VK_NULL_HANDLE;
    dropped_image = false;
    rl_vkacct_from(0xabc);
    CHECK_EQ(make((VkDevice)7, &info, NULL, &image), VK_SUCCESS);
    rl_vkacct_site_stats st;
    CHECK(rl_vkacct_site_get(0, &st) && st.kind == RL_VKACCT_IMAGE && st.at == 0xabc && st.device == 7);
    CHECK(st.made == 1 && st.gone == 0 && st.bytes == 48);
    drop((VkDevice)7, image, NULL);
    CHECK(dropped_image && rl_vkacct_site_get(0, &st) && st.gone == 1);
    rl_vkacct_test_reset(0);
}
#endif

TEST(vkacct_device_lookup_through_shared_dispatch)
{
    rl_vkacct_test_reset(60);
    rlvk_gipa_fn gipa = (rlvk_gipa_fn)rl_vkacct_wrap_gipa((void *)(uintptr_t)f_gipa);
    rlvk_gipa_fn gdpa = (rlvk_gipa_fn)gipa(0, "vkGetDeviceProcAddr");
    CHECK(gdpa != NULL);
    CHECK(!gdpa(1, "vkUnknown"));
    destroy_fn drop = (destroy_fn)gdpa(1, "vkDestroyBuffer");
    CHECK(drop && drop != f_destroy);
    drop(1, 0, NULL);
}

TEST(vkacct_alarm_names_the_churning_function_and_its_ms_every_window)
{
    setup(20, 1);
    alloc_ns = 150000; /* 0.15 ms per allocation, once per present: an alarm in every window, from the first */
    for (int p = 0; p < 70; p++) {
        churn_site(1);
        rl_vkacct_present();
    }
    done();
    CHECK(fake_ns >= 70 * alloc_ns);
    CHECK(count("vk churn: vkAllocateMemory (device memory) at churn_site+0x") == 3);
    CHECK(strstr(logbuf, "vk churn: vkAllocateMemory (device memory) at churn_site+0x") &&
          strstr(logbuf, ": 1.00/present over presents 0-19, in 100% of presents, destroyed 1.00/present, 8192 bytes/present, 0.150 ms/present"));
    /* The image costs nothing: listed under the alarm, ranked after it. */
    CHECK(count("vk churn site: vkCreateImage (image) at churn_site+0x") == 3);
    const char *a = strstr(logbuf, "vk churn: vkAllocateMemory"), *b = strstr(logbuf, "vk churn site: vkCreateImage");
    CHECK(a && b && a < b);
    CHECK(count("vk accounting cost: ") == 3);
    rl_vkacct_site_stats st;
    CHECK(find(RL_VKACCT_IMAGE, &st) && st.made == 70 && st.gone == 70 && !st.alarmed && st.steady_made == 50);
    CHECK(find(RL_VKACCT_MEMORY, &st) && st.made == 70 && st.gone == 70 && st.bytes == 70 * 8192ull && st.alarmed);
    uint64_t ns, calls;
    rl_vkacct_cost(&ns, &calls);
    CHECK(calls == 280 && ns > 0);
}

TEST(vkacct_a_load_shows_while_it_lasts_and_goes_away)
{
    setup(20, 1);
    rlvk_memory_allocate_info mi = { .allocationSize = 4096 };
    rlvk_handle m;
    for (int p = 0; p < 70; p++) {
        if (p >= 20 && p < 40) { /* a load: 20 presents of slow allocations, kept */
            alloc_ns = 150000;
            V.alloc(1, &mi, NULL, &m);
        }
        rl_vkacct_present();
    }
    done();
    CHECK(count("vk churn:") == 1 && strstr(logbuf, "vk churn: vkAllocateMemory (device memory) at "));
    CHECK(strstr(logbuf, "over presents 20-39, in 100% of presents, destroyed 0.00/present"));
    CHECK(count("over presents 40-59") == 0); /* nothing made: nothing listed, no cost line */
}

TEST(vkacct_a_burst_of_cheap_creations_is_listed_not_alarmed)
{
    setup(20, 1);
    static rlvk_handle keep[500];
    rlvk_buffer_create_info bi = { .size = 4096 };
    for (int p = 0; p < 70; p++) {
        if (p == 15)
            for (int i = 0; i < 500; i++)
                V.cbuf(1, &bi, NULL, &keep[i]);
        if (p == 40)
            for (int i = 0; i < 500; i++)
                V.dbuf(1, keep[i], NULL);
        rl_vkacct_present();
    }
    done();
    CHECK(count("vk churn:") == 0);
    CHECK(count("vk churn site: vkCreateBuffer (buffer)") == 1);
    rl_vkacct_site_stats st;
    CHECK(find(RL_VKACCT_BUFFER, &st) && st.made == 500 && st.gone == 500 && !st.alarmed);
}

TEST(vkacct_slow_churn_under_the_alarm_shows_every_window)
{
    setup(20, 1);
    for (int p = 0; p < 110; p++) {
        if (p % 20 == 0)
            churn_site(1);
        rl_vkacct_present();
    }
    done();
    CHECK(count("vk churn:") == 0);
    CHECK(count("vk churn site: vkCreateImage (image) at churn_site+0x") == 5);
    CHECK(strstr(logbuf, "0.05/present over presents") != NULL);
}

__attribute__((noinline)) static rlvk_handle make_buffer(rlvk_handle dev, const rlvk_buffer_create_info *bi)
{
    rlvk_handle b = 0;
    V.cbuf(dev, bi, NULL, &b);
    __asm__ volatile("" ::: "memory");
    return b;
}

TEST(vkacct_counts_are_exact_and_each_device_calls_its_own_functions)
{
    setup(10, 2);
    calls_dev2 = 0;
    rlvk_buffer_create_info bi = { .size = 100 };
    for (int p = 0; p < 37; p++) {
        rlvk_handle b[3];
        for (int i = 0; i < 3; i++)
            b[i] = make_buffer(2, &bi);
        for (int i = 0; i < 3; i++)
            V.dbuf(2, b[i], NULL);
        rl_vkacct_present();
    }
    done();
    CHECK(calls_dev2 == 111);
    rl_vkacct_site_stats st;
    CHECK(find(RL_VKACCT_BUFFER, &st) && st.made == 111 && st.gone == 111 && st.bytes == 11100 && st.steady_made == 81);
}

static void equal_handles(uintptr_t site2)
{
    setup(1, 1);
    rlvk_gipa_fn gipa = (rlvk_gipa_fn)rl_vkacct_wrap_gipa((void *)(uintptr_t)f_gipa);
    rlvk_gipa_fn gdpa = (rlvk_gipa_fn)gipa(0, "vkGetDeviceProcAddr");
    create_fn make2 = (create_fn)gdpa(2, "vkCreateBuffer");
    destroy_fn drop2 = (destroy_fn)gdpa(2, "vkDestroyBuffer");
    rlvk_buffer_create_info bi = { .size = 64 };
    rlvk_handle a, b;
    uint64_t seed = next_handle;
    rl_vkacct_from(0xaa);
    CHECK_EQ(V.cbuf(1, &bi, NULL, &a), RLVK_SUCCESS);
    next_handle = seed; /* Device 2 can issue the same non-dispatchable handle. */
    bi.size = 256;
    rl_vkacct_from(site2);
    CHECK_EQ(make2(2, &bi, NULL, &b), RLVK_SUCCESS);
    CHECK_EQ(a, b);
    drop2(2, b, NULL);
    rl_vkacct_site_stats first, second;
    CHECK_EQ(rl_vkacct_sites(), 2);
    CHECK(rl_vkacct_site_get(0, &first) && rl_vkacct_site_get(1, &second));
    CHECK_EQ(first.device, 1);
    CHECK_EQ(second.device, 2);
    CHECK(first.at == 0xaa && first.made == 1 && first.bytes == 64);
    CHECK(second.at == site2 && second.made == 1 && second.bytes == 256);
    CHECK_EQ(first.gone, 0);
    CHECK_EQ(second.gone, 1);
    rl_vkacct_present();
    CHECK_EQ(count("device=0x1"), 1);
    CHECK_EQ(count("device=0x2"), 1);
    V.dbuf(1, a, NULL);
    CHECK(rl_vkacct_site_get(0, &first) && rl_vkacct_site_get(1, &second));
    CHECK_EQ(first.gone, 1);
    CHECK_EQ(second.gone, 1);
    done();
}

TEST(vkacct_equal_handles_retire_on_the_creating_device)
{
    equal_handles(0xbb);
}

TEST(vkacct_equal_handles_at_one_call_site_keep_separate_device_totals)
{
    equal_handles(0xaa);
}

TEST(vkacct_equal_handles_survive_table_growth_and_retire_in_reverse_device_order)
{
    enum { pairs = 4096 };
    setup(1, 1);
    rlvk_gipa_fn gipa = (rlvk_gipa_fn)rl_vkacct_wrap_gipa((void *)(uintptr_t)f_gipa);
    rlvk_gipa_fn gdpa = (rlvk_gipa_fn)gipa(0, "vkGetDeviceProcAddr");
    create_fn make2 = (create_fn)gdpa(2, "vkCreateBuffer");
    destroy_fn drop2 = (destroy_fn)gdpa(2, "vkDestroyBuffer");
    static rlvk_handle handles[pairs];
    for (unsigned i = 0; i < pairs; i++) {
        rlvk_buffer_create_info bi = { .size = 64 };
        uint64_t seed = next_handle;
        rl_vkacct_from(0xab);
        CHECK_EQ(V.cbuf(1, &bi, NULL, &handles[i]), RLVK_SUCCESS);
        next_handle = seed;
        bi.size = 128;
        rlvk_handle other;
        rl_vkacct_from(0xab);
        CHECK_EQ(make2(2, &bi, NULL, &other), RLVK_SUCCESS);
        CHECK_EQ(other, handles[i]);
    }
    CHECK_EQ(rl_vkacct_sites(), 2);
    rl_vkacct_tick(RL_VKACCT_FROM_GUEST);
    for (unsigned device = 2; device; device--) {
        destroy_fn drop = device == 2 ? drop2 : V.dbuf;
        for (unsigned i = pairs; i; i--)
            drop(device, handles[i - 1], NULL);
        for (unsigned k = 1; k <= 2; k++) {
            rl_vkacct_site_stats s;
            CHECK(rl_vkacct_site_get(k - 1, &s));
            CHECK_EQ(s.device, k);
            CHECK_EQ(s.at, 0xab);
            CHECK_EQ(s.made, pairs);
            CHECK_EQ(s.gone, k >= device ? pairs : 0);
            CHECK_EQ(s.bytes, 64u * k * pairs);
        }
        rl_vkacct_tick(RL_VKACCT_FROM_GUEST);
    }
    done();
}

TEST(vkacct_a_wrapper_above_names_its_own_caller)
{
    setup(10, 1);
    rlvk_buffer_create_info bi = { .size = 1 };
    rlvk_handle b = 0;
    rl_vkacct_from((uintptr_t)0x1234);
    V.cbuf(1, &bi, NULL, &b);
    V.cbuf(1, &bi, NULL, &b); /* taken once: the next call is counted at its own caller */
    done();
    rl_vkacct_site_stats st;
    CHECK(rl_vkacct_sites() == 2 && rl_vkacct_site_get(0, &st) && st.at == 0x1234 && st.made == 1);
    CHECK(rl_vkacct_site_get(1, &st) && st.at != 0x1234 && st.made == 1);
}

TEST(vkacct_a_guest_frame_takes_the_present_boundary_over_the_presenter)
{
    setup(20, 1);
    alloc_ns = 150000;
    for (int p = 0; p < 70; p++) {
        churn_site(1);
        rl_vkacct_tick(RL_VKACCT_FROM_GUEST);
        rl_vkacct_present(); /* the presenter's tick for the same frame is ignored */
    }
    done();
    CHECK(count("vk churn: vkAllocateMemory (device memory) at churn_site+0x") == 3);
    CHECK(strstr(logbuf, ": 1.00/present over presents 20-39") != NULL);
}

static void set_churn(const char *v)
{
#if defined(_WIN32)
    _putenv_s("RELIFT_VK_CHURN", v ? v : "");
#else
    if (v)
        setenv("RELIFT_VK_CHURN", v, 1);
    else
        unsetenv("RELIFT_VK_CHURN");
#endif
}

TEST(vkacct_off_hands_out_the_real_loader)
{
    set_churn("0");
    rl_vkacct_test_reset(0);
    CHECK(rl_vkacct_wrap_gipa((void *)(uintptr_t)f_gipa) == (void *)(uintptr_t)f_gipa);
    set_churn(NULL);
    rl_vkacct_test_reset(0);
    CHECK(rl_vkacct_wrap_gipa((void *)(uintptr_t)f_gipa) != (void *)(uintptr_t)f_gipa);
    rl_vkacct_test_reset(0);
}

#endif