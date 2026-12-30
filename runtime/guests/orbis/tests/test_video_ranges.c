#include "fragment_cache.h"
#include "hle_handlers.h"
#include "orbis_int.h"
#include "runner.h"
#include "surface_gfx10.h"
#include "videoout.h"
#include "videoout_ranges.h"

#include <relift/settings.h>
#include <relift/window.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>

#define VA UINT64_C(0x202000000)
#define STRIDE (10u << 20)
#define BYTES (1920u * 1080 * 4)

static atomic_uint entered, released;
static rl_window window;
static const rl_window_backend backend;

static int start(void) { return 0; }
static void wake(void) {}
static void loop(bool (*done)(void *), void *arg)
{
    while (!done(arg))
        rl_sleep_ns(1000000);
}

static rl_window *open_window(const char *title, uint32_t w, uint32_t h)
{
    (void)title;
    (void)w;
    (void)h;
    window = (rl_window){ .b = &backend };
    return &window;
}

static void hold(rl_window *win, const uint8_t *rgb, uint32_t w, uint32_t h, uint32_t dw, uint32_t dh)
{
    (void)win;
    (void)rgb;
    (void)w;
    (void)h;
    (void)dw;
    (void)dh;
    unsigned n = atomic_fetch_add(&entered, 1) + 1;
    uint64_t end = rl_clock_ns() + UINT64_C(5000000000);
    while (atomic_load(&released) < n && rl_clock_ns() < end)
        rl_sleep_ns(1000000);
}

static const rl_window_backend backend = {
    .name = "range-test", .init = start, .run = loop, .wake = wake, .open = open_window, .present_rgb = hold
};

static bool observed(uint64_t addr)
{
    uint64_t at;
    size_t size;
    if (rl_orbis_compute_view_lock(VA, &at, &size))
        return true;
    bool busy = rl_orbis_video_observed_locked(addr, 1);
    rl_orbis_compute_view_unlock();
    return busy;
}

static void *reset_port(void *arg)
{
    (void)arg;
    rl_orbis_videoout_reset();
    return NULL;
}

static uint64_t submit(unsigned i)
{
    return h_sceVideoOutSubmitFlip(&(rl_orbis_call){ .a = { 1, i, 1, 42 } });
}

static void register_pair(uint64_t data, uint64_t first)
{
    uint32_t attr[10] = { 0x80000000u, 1, 0, 1920, 1080, 1920 };
    uint64_t addresses[] = { first, first + STRIDE };
    CHECK(rl_orbis_write(data, attr, sizeof attr));
    CHECK(rl_orbis_write(data + 64, addresses, sizeof addresses));
    CHECK_EQ(h_sceVideoOutOpen(&(rl_orbis_call){ .a = { 0xff } }), 1);
    CHECK_EQ(h_sceVideoOutRegisterBuffers(&(rl_orbis_call){ .a = { 1, 0, data + 64, 2, data } }), 0);
    CHECK(observed(first));
    CHECK(observed(first + STRIDE + BYTES - 1));
    CHECK(!observed(first + STRIDE + BYTES));
}

static void exercise(bool held)
{
    rl_orbis_set_bits(34);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    uint64_t data = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), addr;
    CHECK(data);
    int flags = RL_ORBIS_MAP_FIXED | RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_ANON;
    CHECK_EQ(rl_orbis_mmap(VA, 4 * STRIDE, 3, flags, -1, 0, &addr), 0);
    CHECK_EQ(addr, VA);
    register_pair(data, VA);
    CHECK_EQ(submit(0), 0);
    uint64_t end = rl_clock_ns() + UINT64_C(5000000000);
    if (!held) {
        uint64_t count = 0;
        while (!count && rl_clock_ns() < end) {
            CHECK_EQ(h_sceVideoOutGetFlipStatus(&(rl_orbis_call){ .a = { 1, data } }), 0);
            CHECK(rl_orbis_read(data, &count, sizeof count));
            rl_sleep_ns(1000000);
        }
        CHECK_EQ(count, 1);
        CHECK(observed(VA));
        CHECK_EQ(h_sceVideoOutClose(&(rl_orbis_call){ .a = { 1 } }), 0);
        CHECK(!observed(VA));
        return;
    }
    while (!atomic_load(&entered) && rl_clock_ns() < end)
        rl_sleep_ns(1000000);
    CHECK_EQ(atomic_load(&entered), 1);
    for (unsigned i = 1; i < 16; ++i)
        CHECK_EQ(submit(1), 0);
    CHECK_EQ(submit(1), 0x80290012u);
    uint64_t status[8];
    CHECK_EQ(h_sceVideoOutGetFlipStatus(&(rl_orbis_call){ .a = { 1, data } }), 0);
    CHECK(rl_orbis_read(data, status, sizeof status));
    CHECK_EQ(status[0] | status[1] | status[2] | status[4], 0);
    CHECK_EQ(h_sceVideoOutClose(&(rl_orbis_call){ .a = { 1 } }), 0);
    CHECK(observed(VA));
    CHECK(!observed(VA + STRIDE));
    /** The first scanout already copied its pixels. Reuse the same VA for a
     * GPU-only image before the backend returns, then recycle queue slot zero. */
    const uint64_t page = RL_ORBIS_PAGE;
    const rl_orbis_color image = {
        .image = { VA, 128, 128, 512, 4, RL_ORBIS_64KB_R_X, 0, 128 },
        .dcc_base = VA + 4 * RL_ORBIS_PAGE, .dcc_bytes = 4096
    };
    CHECK_EQ(rl_orbis_munmap(VA, 5 * page), 0);
    CHECK_EQ(rl_orbis_direct_allocate(page, 6 * page, 5 * page, page, 12, data), 0);
    CHECK(rl_orbis_write(data, &addr, sizeof addr));
    CHECK_EQ(rl_orbis_direct_map2_inferred(data, 5 * page, 0x30, RL_ORBIS_MAP_FIXED, page, page), 0);
    uint8_t before = 0, after = 1;
    CHECK(!rl_orbis_draw_publish(VA, &before, &after, 1, false));
    CHECK(!rl_orbis_fragment_arm(&image));
    register_pair(data, VA + 2 * STRIDE);
    CHECK_EQ(submit(0), 0);
    CHECK(observed(VA));
    atomic_store(&released, 1);
    end = rl_clock_ns() + UINT64_C(5000000000);
    while (atomic_load(&entered) < 2 && rl_clock_ns() < end)
        rl_sleep_ns(1000000);
    CHECK_EQ(atomic_load(&entered), 2);
    CHECK(!observed(VA));
    CHECK(rl_orbis_fragment_arm(&image));
    CHECK(observed(VA + 2 * STRIDE));
    CHECK(observed(VA + 3 * STRIDE));
    pthread_t reset;
    CHECK_EQ(pthread_create(&reset, NULL, reset_port, NULL), 0);
    end = rl_clock_ns() + UINT64_C(2000000000);
    while (rl_orbis_videoout_primary_open(1) && rl_clock_ns() < end)
        rl_sleep_ns(1000000);
    bool stopped = !rl_orbis_videoout_primary_open(1), retained = observed(VA + 2 * STRIDE);
    atomic_store(&released, 2);
    CHECK_EQ(pthread_join(reset, NULL), 0);
    CHECK(stopped && retained);
    CHECK(!observed(VA + 2 * STRIDE));
    CHECK(!observed(VA + 3 * STRIDE));
}

static int run_held(void *unused)
{
    (void)unused;
    exercise(true);
    atomic_store(&released, UINT32_MAX);
    rl_orbis_videoout_reset();
    return 0;
}

TEST(orbis_fragvideo_held)
{
    CHECK_EQ(unsetenv(RL_WINDOW_ENV), 0);
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("video", "auto"), RL_SETTING_OK);
    rl_window_set_backend(&backend);
    CHECK_EQ(rl_window_main_with_code(run_held, NULL, 0), 0);
    rl_window_set_backend(NULL);
}

TEST(orbis_video_completion_times)
{
    CHECK(!rl_window_backend_current());
    rl_orbis_set_bits(34);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    uint64_t data = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), addr;
    CHECK(data);
    int flags = RL_ORBIS_MAP_FIXED | RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_ANON;
    CHECK_EQ(rl_orbis_mmap(VA, 2 * STRIDE, 3, flags, -1, 0, &addr), 0);
    register_pair(data, VA);
    rl_orbis_call query = { .a = { 1, data } };
    uint64_t record[9] = { [8] = UINT64_MAX };
    CHECK(rl_orbis_write(data, record, sizeof record));
    uint64_t last = 0, us = 0;
    for (unsigned i = 0; i < 2; ++i) {
        uint64_t before = h_sceKernelReadTsc(NULL);
        CHECK_EQ(submit(i), 0);
        uint64_t after = h_sceKernelReadTsc(NULL);
        uint64_t end = rl_clock_ns() + UINT64_C(5000000000);
        do {
            CHECK_EQ(h_sceVideoOutGetFlipStatus(&query), 0);
            CHECK(rl_orbis_read(data, record, sizeof record));
            if (record[0] == i + 1)
                break;
            rl_sleep_ns(1000000);
        } while (rl_clock_ns() < end);
        CHECK_EQ(record[0], i + 1);
        CHECK(record[2] > last);
        CHECK(record[1] > us && record[1] <= rl_orbis_elapsed_us());
        CHECK(record[4] >= before && record[4] <= after);
        CHECK(record[2] >= record[4] && record[2] <= h_sceKernelReadTsc(NULL));
        CHECK_EQ(record[8], UINT64_MAX);
        last = record[2];
        us = record[1];
    }
    query.a[0] = 2;
    CHECK_EQ(h_sceVideoOutGetFlipStatus(&query), 0x8029000bu);
    query.a[0] = 1;
    CHECK_EQ(h_sceVideoOutClose(&query), 0);
    CHECK_EQ(h_sceVideoOutGetFlipStatus(&query), 0x8029000bu);
    CHECK_EQ(h_sceVideoOutOpen(&(rl_orbis_call){ .a = { 0xff } }), 1);
    CHECK_EQ(h_sceVideoOutGetFlipStatus(&query), 0);
    CHECK(rl_orbis_read(data, record, sizeof record));
    CHECK_EQ(record[1] | record[2] | record[4], 0);
    rl_orbis_videoout_reset();
}

TEST(orbis_fragvideo_headless)
{
    CHECK(!rl_window_backend_current());
    exercise(false);
    rl_orbis_videoout_reset();
}
