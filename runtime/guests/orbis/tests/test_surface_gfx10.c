/** @file test_surface_gfx10.c
 * @brief Independent addrlib tile checks.
 */
#include "surface_gfx10.h"
#include "runner.h"

/** @brief Row-major offset folds of the complete 64 KiB tile from AMD
 * gfx10SwizzlePattern.h, Navi1x 16 pipes, 1xaa, slice zero. */
TEST(pm4_gfx10_addrlib_tiles)
{
    const uint64_t hashes[] = { UINT64_C(0x6986008f7247e325), UINT64_C(0x641dea300d3ac325), UINT64_C(0xdb4f0efb9b912325),
                                UINT64_C(0xb51065f3e906c325), UINT64_C(0xb877537d8f74c325) };
    uint64_t offset;
    for (unsigned i = 0; i < 5; i++) {
        unsigned mode = i == 1 || i == 2 ? 24 : 27, bytes = i >= 3 ? 1u << i : i == 2 ? 2 : 4;
        unsigned height = bytes >= 8 ? 64 : 128, width = 65536 / height / bytes;
        uint64_t hash = UINT64_C(14695981039346656037);
        for (unsigned y = 0; y < height; y++) {
            for (unsigned x = 0; x < width; x++) {
                CHECK(rl_orbis_gfx10_offset(mode, bytes, width, x, y, 0, &offset));
                hash = (hash ^ offset) * UINT64_C(1099511628211);
            }
        }
        CHECK(hash == hashes[i]);
        CHECK(rl_orbis_gfx10_offset(mode, bytes, 3 * width, width, height, 0xCF, &offset));
        CHECK(offset == (bytes == 8 ? 0x4C700 : bytes == 16 ? 0x4C300 : 0x4CF00));
    }
    CHECK(!rl_orbis_gfx10_offset(27, 4, 130, 0, 0, 0, &offset));
    CHECK(!rl_orbis_gfx10_offset(27, 4, 128, 128, 0, 0, &offset));
    CHECK(!rl_orbis_gfx10_offset(27, 4, 128, 0, 0, 16, &offset));
    CHECK(!rl_orbis_gfx10_offset(27, 2, 256, 0, 0, 0, &offset));
    CHECK(!rl_orbis_gfx10_offset(26, 4, 128, 0, 0, 0, &offset));
}
