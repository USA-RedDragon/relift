#include "runner.h"
#include "pacing_test.h"
#include "frame_pacing.h"

static void check_gx2_swap_pacing(uint32_t interval)
{
    const uint64_t epoch = 12345;
    uint64_t now = epoch;
    uint32_t wrong_deadlines = 0;
    for (uint64_t i = 1; i <= PACING_TEST_FRAMES; i++) {
        now += gx2_vsync_wait_at_ns(epoch, now, now, interval, true, false);
        wrong_deadlines += now != epoch + i * interval * PACING_TEST_SECOND / 60u;
    }
    CHECK_EQ(now - epoch, PACING_TEST_FRAMES * interval * PACING_TEST_SECOND / 60u);
    CHECK_EQ(wrong_deadlines, 0u);
}

TEST(wiiu_gx2_swaps_keep_the_60_hz_phase) { check_gx2_swap_pacing(1); }
TEST(wiiu_gx2_swaps_keep_the_30_hz_phase) { check_gx2_swap_pacing(2); }

TEST(wiiu_gx2_interval_changes_stay_on_the_original_vsync_grid)
{
    const uint64_t epoch = 12345;
    uint64_t flip = epoch + 16666666u + 11u;
    uint64_t due = epoch + 50000000u;
    CHECK_EQ(gx2_vsync_wait_at_ns(epoch, flip, flip, 2, true, false), due - flip);
    CHECK_EQ(gx2_vsync_wait_at_ns(epoch, flip, due - 1, 2, false, true), 0u);
    CHECK_EQ(gx2_vsync_wait_at_ns(epoch, flip, due - 1, 2, false, false), 1u);
    CHECK_EQ(gx2_vsync_wait_at_ns(epoch, flip, due, 2, true, false), 0u);
    CHECK_EQ(gx2_vsync_wait_at_ns(epoch, flip, due, 2, false, true), 33333333u);
    CHECK_EQ(gx2_last_vsync_ns(epoch, due - 1), epoch + 33333333u);
    CHECK_EQ(gx2_last_vsync_ns(epoch, due), due);
}
