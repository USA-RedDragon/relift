#include "fragment_cache.h"
#include "videoout_ranges.h"
#include "fragment_projection.h"
#include "runner.h"
#include "surface_gfx10.h"

#include <relift/settings.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>

#define BASE UINT64_C(0x200010000)
#define PAGE RL_ORBIS_PAGE
#define DCC (BASE + 4 * PAGE)
#define MIRROR (BASE + 8 * PAGE)

static const rl_orbis_color small = {
    .image = { BASE, 128, 128, 512, 4, RL_ORBIS_64KB_R_X, 0, 128 },
    .dcc_base = DCC + 4096, .dcc_bytes = 4096
};

static int attach(uint64_t out, uint64_t va, unsigned offset, unsigned pages, uint32_t prot)
{
    if (!rl_orbis_write(out, &va, sizeof va))
        return -1;
    return rl_orbis_direct_map2_inferred(out, pages * PAGE, prot, RL_ORBIS_MAP_FIXED, (offset + 1) * PAGE, PAGE);
}

static uint64_t init(unsigned pages)
{
    rl_orbis_set_bits(34);
    if (rl_orbis_init_ps5_space(NULL, false, 0))
        return 0;
    uint64_t out = rl_orbis_kernel_alloc(PAGE);
    return out && !rl_orbis_direct_allocate(PAGE, (pages + 1) * PAGE, pages * PAGE, PAGE, 12, out) ? out : 0;
}

static rl_fragment_result snapshot(const rl_orbis_color *color, rl_fragment_region *rows, size_t cap, size_t *n)
{
    uint64_t at;
    size_t bytes;
    if (rl_orbis_compute_view_lock(BASE, &at, &bytes))
        return RL_FRAG_INCOMPLETE;
    rl_fragment_result rc = rl_orbis_fragment_facts_locked(color, rows, cap, n);
    rl_orbis_compute_view_unlock();
    return rc;
}

TEST(orbis_fragfacts_rows)
{
    uint64_t out = init(5);
    CHECK(out);
    CHECK_EQ(attach(out, BASE, 0, 4, 0x30), 0);
    rl_fragment_region rows[5];
    size_t n = 99;
    CHECK_EQ(snapshot(&small, rows, 5, &n), RL_FRAG_INCOMPLETE);
    CHECK_EQ(n, 0);
    CHECK_EQ(attach(out, DCC, 4, 2, 0x30), RL_ORBIS_EINVAL);
    CHECK_EQ(snapshot(&small, rows, 5, &n), RL_FRAG_INCOMPLETE);
    CHECK_EQ(attach(out, DCC, 4, 1, 0x30), 0);
    CHECK_EQ(attach(out, MIRROR, 3, 2, 0x30), 0);
    CHECK_EQ(snapshot(&small, rows, 3, &n), RL_FRAG_CAPACITY);
    CHECK_EQ(n, 0);
    CHECK_EQ(snapshot(&small, rows, 5, &n), RL_FRAG_OK);
    CHECK_EQ(n, 3);
#if defined(__linux__)
    for (size_t i = 0; i < n; ++i)
        CHECK_EQ(rows[i].delta_view_size, 0);
    CHECK(!rl_orbis_fragment_arm(&small));
#endif
    uint8_t before = 0, after = 1;
    CHECK(!rl_orbis_draw_publish(BASE, &before, &after, 1, false));
    CHECK_EQ(snapshot(&small, rows, 5, &n), RL_FRAG_OK);
    CHECK_EQ(n, 3);
    for (size_t i = 0; i < n; ++i) {
        CHECK(rows[i].direct && rows[i].isolated);
        CHECK(rows[i].unobserved);
        CHECK_EQ(rows[i].allocation_size, 5 * PAGE);
        CHECK_EQ(rows[i].delta_view_size, 5 * PAGE);
        CHECK(rows[i].mapping.lifetime && rows[i].mapping.view);
        CHECK_EQ(rows[i].mapping.lifetime, rows[0].mapping.lifetime);
        CHECK_EQ(rows[i].mapping.size % PAGE, 0);
    }
    rl_fragment_cache *cache = calloc(1, sizeof *cache);
    CHECK(cache);
    /** Reproduce a checked address remapped before registration commits. */
    rl_video_range last = { MIRROR + PAGE + 8191, 1 };
    CHECK(rl_orbis_video_register(1, 0, 1, &last));
    CHECK_EQ(snapshot(&small, rows, 5, &n), RL_FRAG_OK);
    CHECK_EQ(rl_fragment_rebuild(cache, &small, rows, n, 1, true), RL_FRAG_OBSERVER);
    CHECK(rl_orbis_video_cancel(1));
    CHECK_EQ(snapshot(&small, rows, 5, &n), RL_FRAG_OK);
    CHECK_EQ(rl_fragment_rebuild(cache, &small, rows, n, 1, true), RL_FRAG_OK);
    CHECK_EQ(cache->value.count[0], 2);
    CHECK_EQ(cache->value.count[1], 2);
    CHECK_EQ(cache->value.inverse[1][1].addr, MIRROR + PAGE + 4096);
    CHECK_EQ(cache->value.inverse[1][1].size, 4096);
    free(cache);
    CHECK_EQ(rl_orbis_munmap(MIRROR, 2 * PAGE), 0);
    /** Only 4 KiB of this host page belongs to DCC. Even a NONE CPU view
     * has shared backing and is not an isolated GPU-only mapping. */
    uint64_t va = MIRROR;
    CHECK(rl_orbis_write(out, &va, sizeof va));
    CHECK_EQ(rl_orbis_direct_map(out, PAGE, 0, RL_ORBIS_MAP_FIXED, 5 * PAGE, PAGE), 0);
    CHECK_EQ(snapshot(&small, rows, 5, &n), RL_FRAG_CPU_VISIBLE_ALIAS);
    CHECK_EQ(n, 0);
    CHECK_EQ(rl_orbis_munmap(MIRROR, PAGE), 0);
    CHECK_EQ(attach(out, MIRROR, 4, 1, RL_ORBIS_PROT_GPU_READ), 0);
    CHECK_EQ(snapshot(&small, rows, 5, &n), RL_FRAG_UNKNOWN_RIGHTS);
    CHECK_EQ(rl_orbis_munmap(MIRROR, PAGE), 0);
    CHECK_EQ(rl_orbis_munmap(DCC, PAGE), 0);
    va = DCC;
    CHECK(rl_orbis_write(out, &va, sizeof va));
    CHECK_EQ(rl_orbis_reserve_range(out, PAGE, true, false, 0), 0);
    CHECK_EQ(snapshot(&small, rows, 5, &n), RL_FRAG_INCOMPLETE);
}

TEST(orbis_fragvideo_ranges)
{
    uint64_t out = init(5);
    CHECK(out);
    CHECK_EQ(attach(out, BASE, 0, 5, 0x30), 0);
    CHECK_EQ(attach(out, MIRROR, 4, 1, 0x30), 0);
    uint8_t before = 0, after = 1;
    CHECK(!rl_orbis_draw_publish(BASE, &before, &after, 1, false));
    uint64_t id = rl_orbis_fragment_arm(&small);
    CHECK(id);
    rl_video_range pair[] = { { BASE, 1 }, { UINT64_MAX - 2, 4 } };
    CHECK(!rl_orbis_video_register(1, 0, 2, pair));
    CHECK(!rl_orbis_video_register(1, 15, 2, pair));
    CHECK(!rl_orbis_video_register(0, 0, 1, pair));
    CHECK(rl_orbis_fragment_current(&small, id));
    rl_video_range adjacent = { MIRROR + 8192, 1 };
    CHECK(rl_orbis_video_register(1, 0, 1, &adjacent));
    CHECK(rl_orbis_fragment_current(&small, id));
    CHECK(!rl_orbis_video_register(1, 0, 1, pair));
    CHECK(!rl_orbis_video_enqueue(1, 16, 0));
    CHECK(!rl_orbis_video_enqueue(1, 0, 1));
    CHECK(rl_orbis_video_enqueue(1, 0, 0));
    CHECK(!rl_orbis_video_enqueue(1, 0, 0));
    CHECK(!rl_orbis_video_begin(1, 1, 0));
    CHECK(rl_orbis_video_begin(1, 0, 0));
    CHECK(!rl_orbis_video_cancel(2));
    CHECK(rl_orbis_video_cancel(1));
    CHECK(!rl_orbis_video_end(2, 0));
    CHECK(rl_orbis_video_end(1, 0));
    const uint64_t addresses[] = { BASE, DCC - 1, DCC + 8191, MIRROR + 8191 };
    for (unsigned i = 0; i < sizeof addresses / sizeof addresses[0]; ++i) {
        rl_video_range byte = { addresses[i], 1 };
        CHECK(rl_orbis_video_register(i + 2, 15, 1, &byte));
        CHECK(rl_orbis_video_cancel(i + 2));
        CHECK(!rl_orbis_fragment_current(&small, id));
        CHECK(rl_orbis_video_register(i + 2, 15, 1, &byte));
        CHECK(!rl_orbis_fragment_arm(&small));
        if (i == 3) {
            CHECK_EQ(rl_orbis_munmap(MIRROR, PAGE), 0);
            CHECK(rl_orbis_fragment_arm(&small));
            CHECK_EQ(attach(out, MIRROR, 4, 1, 0x30), 0);
            CHECK(!rl_orbis_fragment_arm(&small));
        }
        CHECK(rl_orbis_video_cancel(i + 2));
        CHECK(!rl_orbis_fragment_current(&small, id));
        id = rl_orbis_fragment_arm(&small);
        CHECK(id);
    }
}

static bool imported(uint64_t addr, uint64_t size)
{
    return addr == DCC && size == PAGE;
}

TEST(orbis_fragfacts_observers)
{
    uint64_t out = init(5);
    CHECK(out);
    CHECK_EQ(attach(out, BASE, 0, 5, 0x30), 0);
    uint8_t before = 0, after = 1;
    CHECK(!rl_orbis_draw_publish(BASE, &before, &after, 1, false));
    uint64_t id = rl_orbis_fragment_arm(&small);
    CHECK(id);
    CHECK_EQ(setenv("RELIFT_ORBIS_CALLS", "capture", 1), 0);
    CHECK(!rl_orbis_fragment_current(&small, id));
    CHECK_EQ(unsetenv("RELIFT_ORBIS_CALLS"), 0);
    CHECK(!rl_orbis_fragment_current(&small, id));
    CHECK_EQ(rl_settings_set("debug.gdb", "11111"), RL_SETTING_OK);
    CHECK(!rl_orbis_fragment_arm(&small));
    CHECK_EQ(rl_settings_set("debug.gdb", "0"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("debug.trace_fn", "trace"), RL_SETTING_OK);
    CHECK(!rl_orbis_fragment_arm(&small));
    CHECK_EQ(rl_settings_set("debug.trace_fn", ""), RL_SETTING_OK);
    CHECK_EQ(setenv("ENABLE_VULKAN_RENDERDOC_CAPTURE", "1", 1), 0);
    CHECK(!rl_orbis_fragment_arm(&small));
    CHECK_EQ(unsetenv("ENABLE_VULKAN_RENDERDOC_CAPTURE"), 0);
    id = rl_orbis_fragment_arm(&small);
    CHECK(id);
    rl_vm *vm = rl_orbis_vm();
    __atomic_store_n(&vm->host_import_hook, imported, __ATOMIC_RELEASE);
    CHECK(!rl_orbis_fragment_current(&small, id));
    rl_fragment_region rows[4];
    size_t n;
    CHECK_EQ(snapshot(&small, rows, 4, &n), RL_FRAG_OBSERVER);
    CHECK_EQ(n, 0);
    __atomic_store_n(&vm->host_import_hook, NULL, __ATOMIC_RELEASE);
    CHECK(!rl_orbis_fragment_current(&small, id));
    CHECK_EQ(rl_cw_init(vm), 0);
    id = rl_orbis_fragment_arm(&small);
    CHECK(id);
    CHECK_EQ(rl_cw_set(out, PAGE, RL_CW_RUN), 0);
    CHECK_EQ(rl_cw_watch(out), 0);
    CHECK(!rl_orbis_fragment_current(&small, id));
    CHECK_EQ(rl_cw_set(out, PAGE, RL_CW_NONE), 0);
    CHECK(!rl_orbis_fragment_current(&small, id));
    CHECK(rl_orbis_fragment_arm(&small));
}

struct remap {
    uint64_t out;
    atomic_int phase;
};

static void *toggle(void *arg)
{
    struct remap *m = arg;
    for (int i = 1; i <= 100; ++i) {
        if (attach(m->out, MIRROR, 4, 1, 3))
            goto failed;
        atomic_store(&m->phase, i);
        while (atomic_load(&m->phase) == i)
            ;
        if (rl_orbis_munmap(MIRROR, PAGE))
            goto failed;
    }
    return NULL;
failed:
    atomic_store(&m->phase, INT_MIN);
    return arg;
}

TEST(orbis_fragfacts_concurrent)
{
    struct remap m = { .out = init(5) };
    CHECK(m.out);
    CHECK_EQ(attach(m.out, BASE, 0, 5, 0x30), 0);
    pthread_t worker;
    CHECK_EQ(pthread_create(&worker, NULL, toggle, &m), 0);
    rl_fragment_region rows[4];
    size_t n;
    for (int i = 1; i <= 100; ++i) {
        while (atomic_load(&m.phase) != i) {
            CHECK(atomic_load(&m.phase) != INT_MIN);
            rl_fragment_result rc = snapshot(&small, rows, 4, &n);
            CHECK((rc == RL_FRAG_OK && n == 1) || (rc == RL_FRAG_CPU_VISIBLE_ALIAS && !n));
        }
        CHECK_EQ(snapshot(&small, rows, 4, &n), RL_FRAG_CPU_VISIBLE_ALIAS);
        atomic_store(&m.phase, -i);
    }
    void *result;
    CHECK_EQ(pthread_join(worker, &result), 0);
    CHECK(!result);
    CHECK_EQ(snapshot(&small, rows, 4, &n), RL_FRAG_OK);
    CHECK_EQ(n, 1);
}

TEST(orbis_fragfacts_cost)
{
    rl_orbis_color c = { .image = { BASE, 3840, 2160, 15360, 4, RL_ORBIS_64KB_R_X, 0, 2176 },
                         .dcc_base = BASE + 15360 * 2176, .dcc_bytes = rl_orbis_gfx10_dcc_bytes(3840, 2160) };
    unsigned pages = (c.dcc_base + c.dcc_bytes - BASE) / PAGE;
    uint64_t out = init(pages);
    CHECK(out);
    rl_fragment_region *rows = calloc(RL_FRAG_LIMIT, sizeof *rows);
    CHECK(rows);
    const unsigned pieces[] = { 1, 100, 2000 };
    for (unsigned k = 0; k < 3; ++k) {
        unsigned count = pieces[k];
        for (unsigned i = 0; i < count; ++i) {
            unsigned start = i * pages / count, end = (i + 1) * pages / count;
            CHECK_EQ(attach(out, BASE + start * PAGE, start, end - start, 0x30), 0);
        }
        uint8_t before = 0, after = 1;
        CHECK(!rl_orbis_draw_publish(BASE, &before, &after, 1, false));
        size_t n;
        CHECK_EQ(snapshot(&c, rows, RL_FRAG_LIMIT, &n), RL_FRAG_OK);
        CHECK_EQ(n, count);
        uint64_t begin = rl_clock_ns();
        for (unsigned j = 0; j < 100; ++j) {
            CHECK_EQ(snapshot(&c, rows, RL_FRAG_LIMIT, &n), RL_FRAG_OK);
            CHECK_EQ(n, count);
        }
        fprintf(stderr, "fragfacts 4K + DCC mappings=%u mean_ns=%.0f\n", count, (rl_clock_ns() - begin) / 100.0);
        for (unsigned i = 0; i < count; ++i) {
            unsigned start = i * pages / count, end = (i + 1) * pages / count;
            CHECK_EQ(rl_orbis_munmap(BASE + start * PAGE, (end - start) * PAGE), 0);
        }
    }
    free(rows);
}
