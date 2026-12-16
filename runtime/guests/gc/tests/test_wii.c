/** @file test_wii.c
 * @brief Broadway memory and Hollywood interrupt delivery.
 */
#include "runner.h"
#include "hollywood.h"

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
