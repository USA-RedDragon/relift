#ifndef RELIFT_ORBIS_TEST_PIXEL_VM_H
#define RELIFT_ORBIS_TEST_PIXEL_VM_H

#include "pixel_vm.h"
#include <string.h>

static int pixel_vm_map(uint64_t slot, uint64_t addr, uint32_t prot)
{
    if (!rl_orbis_write(slot, &addr, sizeof addr))
        return -1;
    return rl_orbis_direct_map2_inferred(slot, RL_ORBIS_PAGE, prot, RL_ORBIS_MAP_FIXED, RL_ORBIS_PAGE, RL_ORBIS_PAGE);
}

TEST(pm4_pixel_atomic_vm_publication)
{
    rl_orbis_set_bits(34);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    const uint64_t page = RL_ORBIS_PAGE, base = UINT64_C(0x200010000), alias = base + page;
    uint64_t slot = rl_orbis_kernel_alloc(page);
    CHECK(slot);
    CHECK_EQ(rl_orbis_direct_allocate(page, 2 * page, page, page, 12, slot), 0);
    CHECK_EQ(pixel_vm_map(slot, base, 0x33), 0);
    uint32_t seed[] = { 71, 5, 31, 7, 32, 9, 33, 11, 34, 72 }, actual[10];
    CHECK(rl_orbis_agc_write(base, seed, sizeof seed));
    uint32_t before[2][4] = { { 0 } }, after[2][4] = { { 6, 99, 7, 99 }, { 10, 99, 12, 99 } };
    rl_pixel_output out[2];
    for (unsigned i = 0; i < 2; ++i)
        out[i] = (rl_pixel_output){ .addr = base + 4 + i * 16, .width = 1, .height = 2, .pitch = 8,
            .before = (uint8_t *)before[i], .after = (const uint8_t *)after[i] };
    rl_pixel_vm vm;
    CHECK(rl_pixel_preload(&vm, out, 3));
    CHECK(rl_pixel_publish(&vm));
    rl_pixel_output saved = out[1];
    out[1].addr = alias - 12;
    CHECK(rl_pixel_preload(&vm, out, 2));
    out[1] = saved;
    out[1].pitch = SIZE_MAX - 3;
    CHECK(rl_pixel_preload(&vm, out, 2));
    out[1] = saved;
    out[1].addr -= 4;
    CHECK(rl_pixel_preload(&vm, out, 2));
    CHECK_EQ(before[0][0], 0);
    out[1].addr += 4;
    CHECK_EQ(pixel_vm_map(slot, alias, 0x33), 0);
    const char *reason = rl_pixel_preload(&vm, out, 1);
    CHECK(reason && !strcmp(reason, "pixel atomic physical alias"));
    CHECK_EQ(rl_orbis_munmap(alias, page), 0);
    CHECK(!rl_pixel_preload(&vm, out, 2));
    CHECK_EQ(pixel_vm_map(slot, alias, 0x30), 0);
    CHECK_EQ(rl_orbis_munmap(alias, page), 0);
    CHECK(rl_pixel_publish(&vm));
    CHECK(rl_orbis_agc_read(base, actual, sizeof actual));
    CHECK(!memcmp(actual, seed, sizeof seed));
    CHECK(!rl_pixel_preload(&vm, out, 2));
    CHECK_EQ(rl_orbis_munmap(base, page), 0);
    CHECK_EQ(pixel_vm_map(slot, base, 0x33), 0);
    CHECK(rl_pixel_publish(&vm));
    CHECK(rl_orbis_agc_read(base, actual, sizeof actual));
    CHECK(!memcmp(actual, seed, sizeof seed));
    CHECK(!rl_pixel_preload(&vm, out, 2));
    seed[7] = 17;
    CHECK(rl_orbis_agc_write(out[1].addr + 8, seed + 7, sizeof *seed));
    CHECK(rl_pixel_publish(&vm));
    CHECK(rl_orbis_agc_read(base, actual, sizeof actual));
    CHECK(!memcmp(actual, seed, sizeof seed));
    CHECK(!rl_pixel_preload(&vm, out, 2));
    CHECK_EQ(before[0][0], 5);
    CHECK_EQ(before[1][2], 17);
    CHECK(!rl_pixel_publish(&vm));
    CHECK(rl_pixel_publish(&vm));
    const uint32_t expected[] = { 71, 6, 31, 7, 32, 10, 33, 12, 34, 72 };
    CHECK(rl_orbis_agc_read(base, actual, sizeof actual));
    CHECK(!memcmp(actual, expected, sizeof expected));
    CHECK_EQ(rl_orbis_munmap(base, page), 0);
    CHECK_EQ(pixel_vm_map(slot, base, 0x30), 0);
    CHECK(rl_pixel_preload(&vm, out, 1));
    CHECK_EQ(rl_orbis_munmap(base, page), 0);
    CHECK_EQ(pixel_vm_map(slot, base, 0x13), 0);
    CHECK(rl_pixel_preload(&vm, out, 1));
}

#endif
