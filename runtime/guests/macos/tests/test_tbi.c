/**
 * @file test_tbi.c
 * @brief Top-byte ignore for data on the macOS layout, compiled as the macOS build compiles lifted code
 * (RL_ARM64_DATA_TBI): a load or store through a pointer with a tag in bits 63:56 reaches the untagged address, and the
 * exclusive monitor sees a tagged and an untagged address as the same, as an M2 does (runtime/tools/macos/pacbits.c).
 */
#define RL_ARM64_DATA_TBI 1

#include "mac_priv.h"
#include "runner.h"

static uint8_t *guest_mem(void)
{
    static const rl_guest_desc guest = { .name = "macos", .page_size = MAC_PAGE, .address_bits = 39, .tick_hz = 24000000 };
    if (!mac.vm.base) {
        if (rl_core_init(&guest, rl_arm64_cpu()) != 0 || rl_vm_init(&mac.vm, 39, 0) != 0)
            return NULL;
    }
    if (rl_vm_set(&mac.vm, 0x210000000ull, MAC_PAGE, RL_VM_RW, 1, RL_VM_FRESH) != 0)
        return NULL;
    return mac.vm.base;
}

TEST(tagged_data_accesses_reach_the_untagged_address)
{
    uint8_t *mem = guest_mem();
    CHECK(mem != NULL);
    const uint64_t a = 0x210000040ull;
    rl_st64(mem, a | (0x5aull << 56), 0x1122334455667788ull);
    CHECK_EQ(rl_ld64(mem, a), 0x1122334455667788ull);
    CHECK_EQ(rl_ld32(mem, a | (0xffull << 56)), 0x55667788u);
    rl_st8(mem, a | (0x01ull << 56), 0xee);
    CHECK_EQ(rl_ld8(mem, a), 0xee);
    CHECK_EQ(rl_ldar(mem, a | (0x80ull << 56), 8), 0x11223344556677eeull);
}

TEST(the_exclusive_monitor_ignores_the_tag)
{
    uint8_t *mem = guest_mem();
    CHECK(mem != NULL);
    const uint64_t a = 0x210000080ull;
    rl_st64(mem, a, 7);
    rl_excl m = { 0 };
    CHECK_EQ(rl_ldx(&m, mem, a | (0x3cull << 56), 8, 0), 7u);
    CHECK_EQ(rl_stx(&m, mem, a, 8, 9, 0), 0u);
    CHECK_EQ(rl_ld64(mem, a), 9u);
}

TEST(the_mask_keeps_every_address_bit)
{
    CHECK_EQ(RL_TBI(0xff7fffffffffffffull), 0x007fffffffffffffull);
    CHECK_EQ(RL_TBI(0x0000000180123450ull), 0x0000000180123450ull);
}
