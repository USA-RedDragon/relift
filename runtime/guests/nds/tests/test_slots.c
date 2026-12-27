#include "ndst.h"

#define MBK(n) (0x0400403Cu + 4u * (n))
#define A7ROM 0x04004001u

TEST(dsi_arm9_mbk_registers_apply_masks_and_arm7_write_ownership)
{
    ndst *t = ndst_new();
    rl_nds_set_dsi(t->m, true);
    for (unsigned n = 1; n <= 5; n++) {
        w9(t, MBK(n), 4, 0xFFFFFFFFu);
        uint32_t expected = n == 1 ? 0x8D8D8D8Du : 0x9F9F9F9Fu;
        CHECK_EQ(r9(t, MBK(n), 4), expected);
        w7(t, MBK(n), 4, 0);
        CHECK_EQ(r7(t, MBK(n), 4), expected);
        w9(t, MBK(n) + 1, 1, 0);
        CHECK_EQ(r9(t, MBK(n), 4), expected & 0xFFFF00FFu);
    }
    for (unsigned n = 6; n <= 8; n++) {
        w9(t, MBK(n), 4, 0xFFFFFFFFu);
        CHECK_EQ(r9(t, MBK(n), 4), n == 6 ? 0x1FF03FF0u : 0x1FF83FF8u);
        w7(t, MBK(n), 4, 0);
        CHECK_EQ(r7(t, MBK(n), 4), 0);
        CHECK(r9(t, MBK(n), 4) != 0);
    }
    w7(t, MBK(9), 4, 0xFFFFFFFFu);
    w9(t, MBK(9), 4, 0);
    CHECK_EQ(r9(t, MBK(9), 4), 0x00FFFF0Fu);
}

TEST(dsi_a7rom_byte_alias_preserves_arm9_bits_and_is_set_only)
{
    ndst *t = ndst_new();
    CHECK_EQ(r7(t, A7ROM, 1), 0);
    w7(t, A7ROM, 1, 0xFF);
    CHECK_EQ(r7(t, A7ROM, 1), 0);
    rl_nds_set_dsi(t->m, true);
    CHECK_EQ(r7(t, A7ROM, 1), 1);
    w7(t, A7ROM, 1, 2);
    CHECK_EQ(r7(t, A7ROM, 1), 3);
    w7(t, A7ROM, 1, 0);
    CHECK_EQ(r7(t, A7ROM - 1u, 2), 0x0301u);
    CHECK_EQ(r9(t, A7ROM, 1), 0);
}
