/**
 * @file camfind_walk.h
 * @brief Recorded camera matrices of Pokemon Scarlet's walk (obj-motion runs W7, W8, W10 on an RTX 3070,
 * RELIFT_NVN_MOTION_DUMP check-<frame>.bin): vertex bank 2 +0x0 as stored (column major, clip y up, reversed depth),
 * float bits. W7 481: when the camera was found. Frames the whole-frame depth score dropped it on: W7 1458 (0.931
 * against 0.901 still), W7 1487 (0.870 against 0.791), W8 1689 (0.846 against 0.887), W10 1621 (the matrix of
 * frame 1622, unchanged there, dropped at 1623 with 0.942 against 0.942). W7 1807: the battle intro zoom (2.7 times
 * the focal length). Generated from the dump files; not edited by hand.
 */
#include <stdint.h>

static const uint32_t w7_481[16] = {
    0x3fa70b95, 0xbd26b4a9, 0x371a974d, 0xbe30e7ed, 0x00000000, 0x401606bb, 0x36b2140d, 0xbdcbc89b,
    0xbe6b9962, 0xbe6c657b, 0x385b379a, 0xbf7adc5e, 0xc4efe2a3, 0xc47b51ad, 0x3ee05540, 0xc50a6e1d,
};
static const uint32_t w7_1458[16] = {
    0x3fa70b95, 0xbd26b4a9, 0x371a974d, 0xbe30e7ed, 0x00000000, 0x401606bb, 0x36b2140d, 0xbdcbc89b,
    0xbe6b9962, 0xbe6c657b, 0x385b379a, 0xbf7adc5e, 0xc4efe2a2, 0xc47b53d6, 0x3ee05616, 0xc50a7008,
};
static const uint32_t w7_1487[16] = {
    0x3fa70c1e, 0xbd26a38e, 0x371a8768, 0xbe30d5bc, 0x00000000, 0x401606bb, 0x36b21412, 0xbdcbc8a1,
    0xbe6b812b, 0xbe6c6646, 0x385b384d, 0xbf7add2a, 0xc4efdbe1, 0xc47baace, 0x3ee07e67, 0xc50acc4c,
};
static const uint32_t w7_1807[16] = {
    0x4061a0f5, 0x3ea4ceb1, 0xb6c41f25, 0x3de06e75, 0x00000000, 0x40b72fa9, 0x37bcb9ee, 0xbed7f7f6,
    0x3edbc66e, 0xc029326c, 0x38495865, 0xbf6668bc, 0xc5201056, 0xc5fcc10e, 0x3ee1fa79, 0xc50e322a,
};
static const uint32_t w8_1689[16] = {
    0x3fa7c64c, 0xbd0d4ccb, 0x37030809, 0xbe15f20f, 0x30299f11, 0x401606bb, 0x36b21419, 0xbdcbc8a8,
    0xbe47b1a3, 0xbe6d6dc8, 0x385c2ca3, 0xbf7bf4c6, 0xc4e5b2bc, 0xc47e1f1d, 0x3ee24a3b, 0xc50ee8b4,
};
static const uint32_t w10_1621[16] = {
    0x3fa70c3a, 0xbd269fe6, 0x371a840a, 0xbe30d1e2, 0x00000000, 0x401606ba, 0x36b21410, 0xbdcbc89e,
    0xbe6b7c07, 0xbe6c666a, 0x385b3873, 0xbf7add56, 0xc4efd90c, 0xc47bb396, 0x3ee0d402, 0xc50b9039,
};
