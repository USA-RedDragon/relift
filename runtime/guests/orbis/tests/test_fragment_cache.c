#include "fragment_cache.h"
#include "fragment_projection.h"
#include "orbis_int.h"
#include "runner.h"
#include "surface_gfx10.h"
#include "vkdev.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define BASE UINT64_C(0x200010000)
#define PAGE RL_ORBIS_PAGE
#define META (BASE + 4 * PAGE)
#define ALIAS (BASE + 8 * PAGE)

static const rl_orbis_color color = {
    .image = { BASE, 123, 127, 512, 4, RL_ORBIS_64KB_R_X, 0, 128 },
    .dcc_base = META, .dcc_bytes = 4096, .write_mask = 15
};

static int attach(uint64_t out, uint64_t addr, unsigned pages, unsigned offset, uint32_t prot)
{
    if (!rl_orbis_write(out, &addr, sizeof addr))
        return -1;
    return rl_orbis_direct_map2_inferred(out, pages * PAGE, prot, RL_ORBIS_MAP_FIXED, (1 + offset) * PAGE, PAGE);
}

static uint64_t setup(void)
{
    rl_orbis_set_bits(34);
    if (rl_orbis_init_ps5_space(NULL, false, 0))
        return 0;
    uint64_t out = rl_orbis_kernel_alloc(PAGE);
    if (!out || rl_orbis_direct_allocate(PAGE, 9 * PAGE, 8 * PAGE, PAGE, 12, out) ||
        attach(out, BASE, 2, 2, 0x30) || attach(out, BASE + 2 * PAGE, 2, 0, 0x30) ||
        attach(out, META, 1, 4, 0x30) || attach(out, ALIAS, 1, 1, 0x30) ||
        attach(out, ALIAS + PAGE, 1, 4, 0x30))
        return 0;
    uint8_t before = 0, after = 1;
    return rl_orbis_draw_publish(BASE, &before, &after, 1, false) ? 0 : out;
}

static uint64_t arm(void)
{
    uint64_t id = rl_orbis_fragment_arm(&color);
    uint8_t byte = 11;
    if (!id || !rl_orbis_agc_read(BASE, &byte, 1) || !rl_orbis_agc_write(ALIAS + PAGE + 4096, &byte, 1) ||
        !rl_orbis_fragment_current(&color, id))
        return 0;
    return id;
}

TEST(orbis_fragcache_scope)
{
    rl_fragment_region rows[] = {
        { { BASE, 65536, 1, 0, 2, RL_VM_NONE, 0x30, true }, 65536, 65536, true, true, false },
        { { META, 4096, 3, 0, 4, RL_VM_NONE, 0x30, true }, PAGE, 0, true, true, false }
    };
    rl_fragment_vm_cache *local = calloc(1, sizeof *local);
    rl_fragment_cache *general = calloc(1, sizeof *general);
    CHECK(local && general);
    CHECK_EQ(rl_fragment_rebuild_vm(local, &color, rows, 2, 1, true), RL_FRAG_OK);
    CHECK(rl_fragment_lookup_vm(local, &color, 1));
    CHECK_EQ(rl_fragment_rebuild(general, &color, rows, 2, 1, true), RL_FRAG_OBSERVER);
    CHECK(!rl_fragment_lookup(general, &color, 1));
    rows[1].mapping.gpu_only = false;
    CHECK_EQ(rl_fragment_rebuild_vm(local, &color, rows, 2, 2, true), RL_FRAG_CPU_VISIBLE_ALIAS);
    CHECK(!rl_fragment_lookup_vm(local, &color, 1));
    free(general);
    free(local);
}

TEST(orbis_fragcache_copy)
{
    CHECK(setup());
    uint64_t id = arm();
    CHECK(id);
    uint8_t saved = 0, byte = 37, got;
    CHECK(rl_orbis_agc_read(META - 1, &saved, 1));
    CHECK(rl_orbis_agc_write(ALIAS + PAGE - 1, &byte, 1));
    CHECK(rl_orbis_agc_read(META - 1, &got, 1));
    CHECK_EQ(got, byte);
    CHECK(rl_orbis_agc_write(META - 1, &saved, 1));
    CHECK(!rl_orbis_fragment_current(&color, id));
    uint64_t next = arm();
    CHECK(next && next != id);
    CHECK(!rl_orbis_fragment_current(&color, id));
    rl_orbis_color altered = color;
    altered.image.pitch *= 2;
    CHECK(!rl_orbis_fragment_current(&altered, next));
    CHECK(!rl_orbis_fragment_arm(&altered));
    CHECK(!rl_orbis_fragment_current(&color, next));
}

TEST(orbis_fragcache_fill)
{
    CHECK(setup());
    uint64_t id = arm();
    CHECK(id);
    uint8_t fill[64], got[64];
    memset(fill, 0x72, sizeof fill);
    CHECK(rl_orbis_agc_write(ALIAS + PAGE + 4096 - sizeof fill, fill, sizeof fill));
    CHECK(rl_orbis_agc_read(META + 4096 - sizeof fill, got, sizeof got));
    CHECK(!memcmp(fill, got, sizeof got));
    CHECK(!rl_orbis_fragment_current(&color, id));
}

TEST(orbis_fragcache_compute)
{
    CHECK(setup());
    uint64_t id = arm();
    CHECK(id);
    uint8_t before = 0, after = 17, got;
    uint64_t start;
    size_t size;
    CHECK(!rl_orbis_compute_view_lock(ALIAS, &start, &size));
    bool ok = rl_orbis_compute_view_write_locked(ALIAS, &after, 1);
    rl_orbis_compute_view_unlock();
    CHECK(ok);
    CHECK(rl_orbis_agc_read(BASE + 3 * PAGE, &got, 1));
    CHECK_EQ(got, after);
    CHECK(!rl_orbis_fragment_current(&color, id));
    id = arm();
    CHECK(id);
    CHECK(!rl_orbis_compute_publish(META, &before, &after, 1, false));
    CHECK(!rl_orbis_fragment_current(&color, id));
    id = arm();
    CHECK(id);
    CHECK(!rl_orbis_draw_publish(ALIAS, &after, &before, 1, false));
    CHECK(!rl_orbis_fragment_current(&color, id));
}

static rl_orbis_pm4 *processor(void)
{
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    if (p) {
        p->read = rl_orbis_agc_read;
        p->write = rl_orbis_agc_write;
        p->ordered_memory = true;
    }
    return p;
}

TEST(orbis_fragcache_dma)
{
    uint64_t out = setup();
    CHECK(out);
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAgcDcbDmaData", 1), 0);
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    uint64_t id = arm();
    CHECK(id);
    uint32_t src[17] = { 43 }, dst[17];
    uint32_t dma[] = { 0xc0055000, 0xe0302000, (uint32_t)out + 128, out >> 32,
                       (uint32_t)out + 256, out >> 32, 0x40000044 };
    CHECK(rl_orbis_write(out + 128, src, sizeof src));
    CHECK(rl_orbis_write(out, dma, sizeof dma));
    CHECK(rl_orbis_pm4_run(p, out, 7));
    CHECK(rl_orbis_read(out + 256, dst, sizeof dst));
    CHECK(!memcmp(src, dst, sizeof src));
    CHECK(rl_orbis_fragment_current(&color, id));
    dma[4] = (uint32_t)ALIAS;
    dma[5] = ALIAS >> 32;
    CHECK(rl_orbis_write(out, dma, sizeof dma));
    CHECK(!rl_orbis_pm4_run(p, out, 7));
    CHECK(strstr(p->error, "unwritable DMA_DATA destination"));
    CHECK(!rl_orbis_fragment_current(&color, id));
    rl_orbis_pm4_free(p);
}

static bool dispatch_store(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_dispatch *d)
{
    (void)user;
    (void)k;
    uint32_t words[] = { d->x, d->y };
    return p->acb && p->worker && p->write(ALIAS, words, sizeof words);
}

TEST(orbis_fragcache_other_queue)
{
    uint64_t out = setup();
    CHECK(out);
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAgcDriverSubmitAcb", 1), 0);
    p->worker = p->acb = true;
    p->cb.dispatch = dispatch_store;
    uint64_t id = arm();
    CHECK(id);
    uint32_t cmd[] = { 0xc0031500, 19, 27, 1, 0x41 }, got[2];
    CHECK(rl_orbis_write(out, cmd, sizeof cmd));
    CHECK(rl_orbis_pm4_run(p, out, 5));
    CHECK(rl_orbis_agc_read(BASE + 3 * PAGE, got, sizeof got));
    CHECK_EQ(got[0], 19);
    CHECK_EQ(got[1], 27);
    CHECK(!rl_orbis_fragment_current(&color, id));
    id = arm();
    CHECK(id);
    uint32_t label[] = { 0xc0033700, 0x00100200, (uint32_t)ALIAS, ALIAS >> 32, 13 };
    CHECK(rl_orbis_write(out, label, sizeof label));
    CHECK(!rl_orbis_pm4_run(p, out, 5));
    CHECK(!rl_orbis_fragment_current(&color, id));
    rl_orbis_pm4_free(p);
}

TEST(orbis_fragcache_topology)
{
    uint64_t out = setup();
    CHECK(out);
    uint64_t id = arm();
    CHECK(id);
    CHECK_EQ(attach(out, ALIAS + 2 * PAGE, 1, 7, 0x30), 0);
    CHECK(!rl_orbis_fragment_current(&color, id));
    id = arm();
    CHECK(id);
    CHECK_EQ(rl_orbis_munmap(ALIAS + 2 * PAGE, PAGE), 0);
    CHECK(!rl_orbis_fragment_current(&color, id));
    id = arm();
    CHECK(id);
    CHECK_EQ(rl_orbis_protect(out, PAGE, RL_ORBIS_PROT_READ), 0);
    CHECK(!rl_orbis_fragment_current(&color, id));
    id = arm();
    CHECK(id);
    CHECK_EQ(rl_orbis_direct_release(PAGE, 8 * PAGE), RL_ORBIS_EBUSY);
    CHECK(!rl_orbis_fragment_current(&color, id));
    id = arm();
    CHECK(id);
    rl_orbis_direct_reset();
    CHECK(!rl_orbis_fragment_current(&color, id));
    CHECK(!rl_orbis_fragment_arm(&color));
}

TEST(orbis_fragcache_cpu)
{
    uint64_t out = setup();
    CHECK(out);
    for (unsigned i = 0; i < 2; ++i) {
        uint64_t id = arm();
        CHECK(id);
        CHECK_EQ(attach(out, ALIAS + 2 * PAGE, 1, i ? 4 : 1, 3), 0);
        CHECK(!rl_orbis_fragment_current(&color, id));
        CHECK(!rl_orbis_fragment_arm(&color));
        CHECK_EQ(rl_orbis_munmap(ALIAS + 2 * PAGE, PAGE), 0);
        CHECK(!rl_orbis_fragment_current(&color, id));
    }
    CHECK(arm());
}

static void *temporary_alias(void *arg)
{
    uint64_t out = *(uint64_t *)arg;
    uint8_t byte = 61;
    uint64_t va = ALIAS + 2 * PAGE;
    if (attach(out, va, 1, 4, 3) || !rl_orbis_write(va, &byte, 1) || rl_orbis_munmap(va, PAGE))
        return arg;
    return NULL;
}

TEST(orbis_fragcache_concurrent)
{
    uint64_t out = setup();
    CHECK(out);
    uint64_t id = arm();
    CHECK(id);
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, temporary_alias, &out), 0);
    for (unsigned i = 0; i < 100; ++i)
        (void)rl_orbis_fragment_current(&color, id);
    void *result;
    CHECK_EQ(pthread_join(thread, &result), 0);
    CHECK(!result);
    uint8_t got;
    CHECK(rl_orbis_agc_read(META, &got, 1));
    CHECK_EQ(got, 61);
    CHECK(!rl_orbis_fragment_current(&color, id));
    CHECK(arm());
    CHECK(!rl_orbis_fragment_current(&color, id));
}

TEST(orbis_fragcache_guard)
{
    CHECK(setup());
    CHECK_EQ(rl_cw_init(rl_orbis_vm()), 0);
    uint64_t id = arm();
    CHECK(id);
    CHECK_EQ(rl_cw_set(ALIAS, PAGE, RL_CW_RUN), 0);
    CHECK(rl_cw_host_code_guarded(rl_orbis_vm(), ALIAS, PAGE));
    CHECK(!rl_cw_host_masked(rl_orbis_vm(), ALIAS, PAGE));
    CHECK(!rl_orbis_fragment_current(&color, id));
    CHECK_EQ(rl_cw_set(ALIAS, PAGE, RL_CW_NONE), 0);
    CHECK(!rl_orbis_fragment_current(&color, id));
    CHECK(arm());
}

TEST(orbis_fragcache_watch)
{
    CHECK(setup());
    CHECK_EQ(rl_cw_init(rl_orbis_vm()), 0);
    CHECK(arm());
    CHECK_EQ(rl_cw_set(ALIAS + PAGE, PAGE, RL_CW_RUN), 0);
    CHECK_EQ(rl_cw_watch(ALIAS + PAGE), 0);
    CHECK(rl_cw_host_masked(rl_orbis_vm(), ALIAS + PAGE, 4096));
    CHECK(!rl_orbis_fragment_arm(&color));
    CHECK_EQ(rl_cw_set(ALIAS + PAGE, PAGE, RL_CW_NONE), 0);
    CHECK(arm());
}

TEST(orbis_fragcache_loss)
{
    CHECK(setup());
    uint64_t id = arm();
    CHECK(id);
    CHECK_EQ(rl_vkdev_result(RLVK_ERROR_DEVICE_LOST), RLVK_ERROR_DEVICE_LOST);
    CHECK(!rl_orbis_fragment_current(&color, id));
    CHECK(!rl_orbis_fragment_arm(&color));
}
