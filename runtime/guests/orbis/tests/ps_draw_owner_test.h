#include "pm4.h"
#include "ps_draw_owner.h"

static const rl_ps_draw_range owner_ranges[] = {
    { ps_gpu, 2 * RL_ORBIS_PAGE, false },
    { ps_gpu + 2 * RL_ORBIS_PAGE, 128, false },
    { ps_gpu + 3 * RL_ORBIS_PAGE, RL_ORBIS_PAGE, true }
};

static uint64_t owner_setup(void)
{
    uint64_t io = ps_refill_setup();
    uint32_t gpu = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    if (!io || ps_map(io, owner_ranges[1].addr, page_bytes, 1, gpu) ||
        ps_map(io, owner_ranges[2].addr, 4 * page_bytes, 1, gpu))
        return 0;
    return io;
}

TEST(orbis_ps_owner_ranges)
{
    CHECK(owner_setup());
    rl_ps_draw_owner owner;
    CHECK(same_reason(rl_ps_draw_own_locked(&owner, owner_ranges, 3), "PS owner unavailable"));
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ps_draw_own_locked(&owner, owner_ranges, 3));
    CHECK_EQ(owner.count, 3);
    for (unsigned i = 0; i < owner.count; ++i)
        CHECK(owner.ranges[i].token && owner.ranges[i].view && owner.ranges[i].lifetime);
    rl_ps_versions_unlock();
    uint32_t payload = 7;
    CHECK(rl_orbis_agc_write(owner_ranges[1].addr + 128, &payload, sizeof payload));
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ps_draw_owned_locked(&owner));
    rl_ps_versions_unlock();
    CHECK(rl_orbis_agc_write(owner_ranges[2].addr, &payload, sizeof payload));
    CHECK(rl_ps_versions_lock());
    CHECK(same_reason(rl_ps_draw_owned_locked(&owner), "PS owner version changed"));
    rl_ps_draw_range bad[] = { owner_ranges[0], owner_ranges[1] };
    bad[1].addr = bad[0].addr + 4;
    CHECK(same_reason(rl_ps_draw_own_locked(&owner, bad, 2), "PS owner overlap or order"));
    CHECK_EQ(owner.count, 0);
    CHECK(rl_ps_draw_owned_locked(&owner));
    bad[0].target = true;
    CHECK(same_reason(rl_ps_draw_own_locked(&owner, bad, 1), "PS owner rights"));
    CHECK(rl_ps_draw_own_locked(&owner, owner_ranges, 0));
    CHECK(rl_ps_draw_own_locked(&owner, owner_ranges, RL_PS_DRAW_RANGES + 1));
    rl_ps_versions_unlock();
}

TEST(orbis_ps_owner_cpu)
{
    uint64_t io = owner_setup();
    CHECK(io);
    uint64_t alias = ps_gpu + 5 * page_bytes;
    CHECK_EQ(ps_map(io, alias, 4 * page_bytes, 1, rw), 0);
    uint32_t payload = 23, result;
    CHECK(rl_orbis_write(alias, &payload, sizeof payload));
    CHECK(rl_orbis_agc_read(owner_ranges[2].addr, &result, sizeof result));
    CHECK_EQ(result, payload);
    rl_ps_draw_owner owner;
    CHECK(rl_ps_versions_lock());
    CHECK(same_reason(rl_ps_draw_own_locked(&owner, owner_ranges, 3), "PS owner CPU visible"));
    CHECK_EQ(owner.count, 0);
    rl_ps_draw_range cpu = { alias, 4, true };
    CHECK(same_reason(rl_ps_draw_own_locked(&owner, &cpu, 1), "PS owner CPU visible"));
    cpu.addr = io;
    CHECK(same_reason(rl_ps_draw_own_locked(&owner, &cpu, 1), "PS owner CPU visible"));
    rl_ps_versions_unlock();
}

static void *owner_queue(void *arg)
{
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){0});
    if (!p)
        return arg;
    p->worker = true;
    p->ordered_memory = true;
    p->read = rl_orbis_agc_read;
    p->write = rl_orbis_agc_write;
    bool ok = rl_orbis_pm4_run(p, *(uint64_t *)arg, 6);
    rl_orbis_pm4_free(p);
    return ok ? NULL : arg;
}

TEST(orbis_ps_owner_queue)
{
    uint64_t io = owner_setup(), addr = owner_ranges[1].addr + 120;
    CHECK(io);
    uint32_t packet[] = { 0xc0043700, 0x00100500, (uint32_t)addr, (uint32_t)(addr >> 32), 7, 19 };
    CHECK(rl_orbis_write(io, packet, sizeof packet));
    rl_ps_draw_owner owner;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        CHECK(rl_ps_versions_lock());
        CHECK(!rl_ps_draw_own_locked(&owner, owner_ranges, 3));
        pthread_t worker;
        void *failed;
        CHECK_EQ(pthread_create(&worker, NULL, owner_queue, &io), 0);
        CHECK(!rl_ps_draw_owned_locked(&owner));
        rl_ps_versions_unlock();
        CHECK_EQ(pthread_join(worker, &failed), 0);
        CHECK(!failed);
        uint32_t words[2];
        CHECK(rl_orbis_agc_read(addr, words, sizeof words));
        CHECK_EQ(words[0], 7);
        CHECK_EQ(words[1], 19);
        CHECK(rl_ps_versions_lock());
        CHECK(same_reason(rl_ps_draw_owned_locked(&owner), "PS owner version changed"));
        rl_ps_versions_unlock();
    }
}

TEST(orbis_ps_owner_remap)
{
    uint64_t io = owner_setup();
    CHECK(io);
    rl_ps_draw_owner owner;
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ps_draw_own_locked(&owner, owner_ranges, 3));
    rl_ps_versions_unlock();
    CHECK_EQ(rl_orbis_munmap(ps_gpu, 2 * page_bytes), 0);
    CHECK_EQ(ps_map(io, ps_gpu, 2 * page_bytes, 2, RL_ORBIS_PROT_GPU_READ), 0);
    CHECK(rl_ps_versions_lock());
    CHECK(same_reason(rl_ps_draw_owned_locked(&owner), "PS owner mapping changed"));
    uint64_t old = owner.ranges[0].view;
    CHECK(!rl_ps_draw_own_locked(&owner, owner_ranges, 3));
    CHECK(owner.ranges[0].view != old);
    rl_ps_versions_unlock();
}

TEST(orbis_ps_owner_observer)
{
    CHECK(owner_setup());
    rl_ps_draw_owner owner;
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ps_draw_own_locked(&owner, owner_ranges, 3));
    rl_ps_versions_unlock();
    rl_video_range late = { owner_ranges[2].addr + page_bytes - 4, 4 };
    CHECK(rl_orbis_video_register(1, 0, 1, &late));
    CHECK(rl_ps_versions_lock());
    CHECK(same_reason(rl_ps_draw_owned_locked(&owner), "PS owner observer"));
    rl_ps_versions_unlock();
    CHECK(rl_orbis_video_cancel(1));
    CHECK(rl_ps_versions_lock());
    CHECK(same_reason(rl_ps_draw_owned_locked(&owner), "PS owner version changed"));
    rl_ps_versions_unlock();
}

TEST(orbis_ps_owner_window)
{
    CHECK(owner_setup());
    rl_ps_draw_owner owner;
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ps_draw_own_locked(&owner, owner_ranges, 3));
    for (unsigned i = 3; i < 4096; ++i)
        CHECK(rl_ps_read_record_locked(ps_gpu, 4));
    CHECK(!rl_ps_draw_owned_locked(&owner));
    CHECK(rl_ps_read_record_locked(ps_gpu, 4));
    CHECK(same_reason(rl_ps_draw_owned_locked(&owner), "PS owner version changed"));
    CHECK(!rl_ps_draw_own_locked(&owner, owner_ranges, 3));
    CHECK(!rl_ps_draw_owned_locked(&owner));
    rl_ps_versions_unlock();
}
