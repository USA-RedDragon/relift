/**
 * @file test_ws_floor.c
 * @brief The working-set minimum's rule: the default by the RAM, the
 * switch's values and the half-RAM cap.
 */
#include "runner.h"
#include "ws_floor.h"

TEST(ws_floor_default_is_a_quarter_of_the_ram_at_most_4096)
{
    CHECK_EQ(rl_ws_floor_mb(32768, NULL), 4096);
    CHECK_EQ(rl_ws_floor_mb(65536, ""), 4096);
    CHECK_EQ(rl_ws_floor_mb(16384, NULL), 4096);
    CHECK_EQ(rl_ws_floor_mb(12288, NULL), 3072);
    CHECK_EQ(rl_ws_floor_mb(8192, NULL), 2048);
    CHECK_EQ(rl_ws_floor_mb(0, NULL), 0);
}

TEST(ws_floor_switch_is_megabytes_capped_at_half_the_ram)
{
    CHECK_EQ(rl_ws_floor_mb(32768, "6000"), 6000);
    CHECK_EQ(rl_ws_floor_mb(32768, "20000"), 16384);
    CHECK_EQ(rl_ws_floor_mb(8192, "4096"), 4096);
    CHECK_EQ(rl_ws_floor_mb(8192, "5000"), 4096);
}

TEST(ws_floor_off_words_mean_none_and_anything_else_the_default)
{
    CHECK_EQ(rl_ws_floor_mb(32768, "0"), 0);
    CHECK_EQ(rl_ws_floor_mb(32768, "off"), 0);
    CHECK_EQ(rl_ws_floor_mb(32768, "no"), 0);
    CHECK_EQ(rl_ws_floor_mb(32768, "false"), 0);
    CHECK_EQ(rl_ws_floor_mb(32768, "on"), 4096);
    CHECK_EQ(rl_ws_floor_mb(32768, "lots"), 4096);
}

TEST(ws_floor_start_does_nothing_off_windows)
{
#if !defined(_WIN32)
    CHECK_EQ(rl_ws_floor_start(), 0);
#endif
}
