/**
 * @file test_lowlat.c
 * @brief The low latency rules: which driver extension a GPU gets for the video.low_latency setting.
 */
#include "lowlat.h"
#include "runner.h"

TEST(lowlat_is_off_unless_asked_and_prefers_reflex)
{
    CHECK_EQ(rl_lowlat_pick(false, true, true), RL_LOWLAT_OFF);
    CHECK_EQ(rl_lowlat_pick(true, true, false), RL_LOWLAT_REFLEX);
    CHECK_EQ(rl_lowlat_pick(true, false, true), RL_LOWLAT_ANTILAG);
    CHECK_EQ(rl_lowlat_pick(true, true, true), RL_LOWLAT_REFLEX);
    CHECK_EQ(rl_lowlat_pick(true, false, false), RL_LOWLAT_OFF);
    CHECK(!rl_lowlat_wants_present_id());
    CHECK(rl_lowlat_swapchain_chain() == NULL);
}
