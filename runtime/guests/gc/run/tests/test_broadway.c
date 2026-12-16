/** @file test_broadway.c
 * @brief The same slow path used by emitted PowerPC accesses.
 */
#include "runner.h"
#include "gcmain.h"
#include "ppc.h"

TEST(wii_broadway_boot_maps_mem2_and_clock_globals)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m != NULL);
    rl_gc_run_attach(m);
    rl_ctx c = {0};
    rl_gc_boot_cpu(&c);
    CHECK_EQ(c.spr[26], 0x90001fff);
    CHECK_EQ(c.spr[34], 0x90001fff);
    CHECK_EQ(c.spr[36], 0xd0001fff);
    uint8_t dol[260] = {[2] = 1, [0x48] = 0x80, [0x49] = 1, [0x93] = 4, [0xe0] = 0x80, [0xe1] = 1};
    uint32_t entry = 0;
    CHECK_EQ(rl_gc_boot_dol(m, dol, sizeof dol, &entry), RL_GC_BOOT_OK);
    CHECK_EQ(rl_gc_load_if(&c, NULL, 1, 0xc00000f8, 4), 243000000);
    CHECK_EQ(rl_gc_load_if(&c, NULL, 1, 0xc00000fc, 4), 729000000);
    rl_gc_cpu_write(&c, NULL, 0x90000020, 4, 0x12345678);
    CHECK_EQ(rl_gc_cpu_read(&c, NULL, 0xd0000020, 4), 0x12345678);
    CHECK_EQ(rl_gc_cpu_read(&c, NULL, 0x10000020, 4), 0x12345678);
    rl_gc_run_attach(NULL);
    rl_gc_destroy(m);
}
