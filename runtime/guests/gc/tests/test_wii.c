/** @file test_wii.c
 * @brief Broadway memory and Hollywood interrupt delivery.
 */
#include "runner.h"
#include "hollywood.h"

TEST(wii_mem2_bounds_and_hollywood_clock)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m != NULL);
    CHECK(rl_gc_ram(m, 0x13ffffff, 1) != NULL);
    CHECK(rl_gc_ram(m, 0x93ffffff, 1) == rl_gc_ram(m, 0xd3ffffff, 1));
    CHECK(rl_gc_ram(m, 0x93ffffff, 1) == rl_gc_ram(m, 0x13ffffff, 1));
    CHECK(!rl_gc_ram(m, 0x13ffffff, 2));
    CHECK(!rl_gc_ram(m, 0x50000000, 1));
    CHECK(!rl_gc_ram(m, 0x10000000, SIZE_MAX));
    rl_gc_write(m, 0xcd800014, 4, 1898437);
    rl_gc_set_now(m, 60750000);
    CHECK_EQ(rl_gc_read(m, 0xcd000010, 4), 1898437);
    CHECK_EQ(rl_gc_read(m, 0xcd000030, 4), 1);
    rl_gc_write(m, 0xcd0000c0, 4, 0x101);
    CHECK_EQ(rl_gc_read(m, 0x0d8000e0, 4), 0x100);
    rl_gc_destroy(m);
    m = rl_gc_create();
    CHECK(!rl_gc_ram(m, 0x90000000, 1));
    rl_gc_destroy(m);
}

static void request(void *user, uint32_t addr) { *(uint32_t *)user = addr; }

TEST(wii_ipc_ack_and_reply_have_separate_latches)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m != NULL);
    uint32_t addr = 0;
    rl_gc_ipc_bind(m, &addr, request, NULL);
    rl_gc_write(m, RL_GC_PI_INTMR, 4, 0x4000);
    rl_gc_write(m, 0xcd000034, 4, 0);
    rl_gc_write(m, 0xcd000000, 4, 0x10000100);
    rl_gc_write(m, 0xcd000004, 4, 0x31);
    CHECK_EQ(addr, 0x10000100);
    CHECK_EQ(rl_gc_read(m, 0xd000004, 4), 0x32);
    CHECK(!rl_gc_external(m));
    rl_gc_write(m, 0xcd000034, 4, 0x40000000);
    CHECK(rl_gc_external(m));
    CHECK(!rl_gc_ipc_ack(m));
    CHECK(!rl_gc_ipc_reply(m, addr));
    rl_gc_write(m, 0xcd000004, 4, 0x32);
    rl_gc_write(m, 0xcd000030, 4, 0x40000000);
    CHECK(!rl_gc_external(m));
    CHECK(rl_gc_ipc_reply(m, addr));
    CHECK(!rl_gc_ipc_reply(m, 1));
    CHECK_EQ(rl_gc_read(m, 0xcd000008, 4), addr);
    CHECK_EQ(rl_gc_read(m, 0xcd000004, 4), 0x34);
    CHECK(rl_gc_external(m));
    rl_gc_destroy(m);
}
