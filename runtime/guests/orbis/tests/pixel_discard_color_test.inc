#include "pixel_discard_color_spv.inc"

TEST(pm4_gfx10_discard_color_packed)
{
    const rl_orbis_graphics ps = { DiscardPackedCode, DiscardPacked, sizeof DiscardPackedCode, sizeof DiscardPacked,
                                   1, 2, 0xc0000, 0x2b02, 4, 64, .shader_mask = 15 };
    discard_center_inputs(ps, DiscardPackedDeadIJ, sizeof DiscardPackedDeadIJ, 0x00003c00, 0x804000ffu);
}

TEST(pm4_gfx10_discard_color_red)
{
    const rl_orbis_graphics ps = { DiscardRedCode, DiscardRed, sizeof DiscardRedCode, sizeof DiscardRed,
                                   1, 2, 0xc0000, 0x2b02, 1, 64, .shader_mask = 1 };
    discard_center_inputs(ps, DiscardRedDeadIJ, sizeof DiscardRedDeadIJ, 0x3e800000, 0x3e800000);
}

TEST(pm4_gfx10_discard_color_pair)
{
    const rl_orbis_graphics ps = { DiscardPairCode, DiscardPair, sizeof DiscardPairCode, sizeof DiscardPair,
                                   1, 2, 0xc0000, 0x2b02, 4, 64, .shader_mask = 3 };
    discard_center_inputs(ps, DiscardPairDeadIJ, sizeof DiscardPairDeadIJ, 0x38003400, 0x38003400);
}
