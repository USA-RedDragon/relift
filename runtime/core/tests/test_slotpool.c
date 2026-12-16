/**
 * @file test_slotpool.c
 * @brief The per-slot pool bookkeeping (slotpool.h) as the stages use it: records land in the slot being recorded, a
 * reap hands back only that slot's pool, and a pool or ring entry is free again only when every slot that recorded
 * into it has been reaped.
 */
#include "runner.h"

#include "slotpool.h"

TEST(slotpool_a_reap_returns_only_its_own_slots_pool)
{
    rl_slot_pools s = { 0 };
    uint64_t pool = 0;
    uint32_t used = 0;
    rl_slot_pools_select(&s, 2, &pool, &used);
    CHECK_EQ(pool, 0);
    pool = 200;
    used = 3;
    rl_slot_pools_select(&s, 5, &pool, &used);
    CHECK_EQ(pool, 0);
    pool = 500;
    used = 2;
    bool idle = true;
    CHECK_EQ(rl_slot_pools_reap(&s, 5, &pool, &used, &idle), 500);
    CHECK(!idle);
    CHECK_EQ(used, 0);
    rl_slot_pools_select(&s, 2, &pool, &used);
    CHECK_EQ(pool, 200);
    CHECK_EQ(used, 3);
}

TEST(slotpool_the_stage_is_idle_only_when_every_slot_is_reaped)
{
    rl_slot_pools s = { 0 };
    uint64_t pool = 0;
    uint32_t used = 0;
    for (uint32_t slot = 0; slot < 4; slot++) {
        rl_slot_pools_select(&s, slot, &pool, &used);
        pool = 100 + slot;
        used = 1;
    }
    bool idle = false;
    for (uint32_t slot = 0; slot < 4; slot++) {
        CHECK(!idle);
        CHECK_EQ(rl_slot_pools_reap(&s, slot, &pool, &used, &idle), 100 + slot);
    }
    CHECK(idle);
}

TEST(slotpool_a_reap_of_a_slot_that_is_not_current_resets_its_stored_pool)
{
    rl_slot_pools s = { 0 };
    uint64_t pool = 0;
    uint32_t used = 0;
    rl_slot_pools_select(&s, 1, &pool, &used);
    pool = 11;
    used = 4;
    rl_slot_pools_select(&s, 7, &pool, &used);
    pool = 77;
    used = 1;
    bool idle = true;
    CHECK_EQ(rl_slot_pools_reap(&s, 1, &pool, &used, &idle), 11);
    CHECK(!idle);
    CHECK_EQ(pool, 77);
    CHECK_EQ(used, 1);
    CHECK_EQ(rl_slot_pools_reap(&s, 7, &pool, &used, &idle), 77);
    CHECK(idle);
}

TEST(slotpool_drain_hands_back_every_pool_once)
{
    rl_slot_pools s = { 0 };
    uint64_t pool = 0;
    uint32_t used = 0;
    for (uint32_t slot = 0; slot < 3; slot++) {
        rl_slot_pools_select(&s, slot, &pool, &used);
        pool = 10 + slot;
    }
    uint64_t sum = 0;
    int n = 0;
    for (uint64_t p; (p = rl_slot_pools_drain(&s, &pool)) != 0; n++)
        sum += p;
    CHECK_EQ(n, 3);
    CHECK_EQ(sum, 10 + 11 + 12);
    CHECK_EQ(pool, 0);
}

TEST(slotpool_ring_gives_an_entry_no_slot_holds)
{
    rl_slot_ring r = { { 0 } };
    CHECK_EQ(rl_slot_ring_pick(&r, 6, 0), 0);
    rl_slot_ring_hold(&r, 0, 3);
    CHECK_EQ(rl_slot_ring_pick(&r, 6, 0), 1);
    CHECK_EQ(rl_slot_ring_pick(&r, 6, 4), 4);
    for (uint32_t i = 1; i < 6; i++)
        rl_slot_ring_hold(&r, i, i);
    CHECK_EQ(rl_slot_ring_pick(&r, 6, 2), -1);
}

TEST(slotpool_ring_entry_is_free_after_every_slot_holding_it_is_reaped)
{
    rl_slot_ring r = { { 0 } };
    rl_slot_ring_hold(&r, 2, 3);
    rl_slot_ring_hold(&r, 2, 4);
    rl_slot_ring_hold(&r, 5, 4);
    CHECK_EQ(rl_slot_ring_release(&r, 6, 9), 0);
    CHECK_EQ(rl_slot_ring_release(&r, 6, 3), 0);
    CHECK_EQ(rl_slot_ring_release(&r, 6, 4), (1u << 2) | (1u << 5));
    CHECK_EQ(rl_slot_ring_pick(&r, 6, 2), 2);
}
