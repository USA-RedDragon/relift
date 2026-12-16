/**
 * @file test_menu_input.c
 * @brief Menu controls on a fake millisecond clock.
 */
#include "runner.h"
#include "menu_input.h"
#include <relift/menu.h>

TEST(menu_hold_repeats_only_directions_and_resets_on_change_or_release)
{
    rl_menu_repeat r = { 0 };
    CHECK_EQ(rl_menu_press(&r, RL_MENU_DOWN, 1, 10), RL_MENU_DOWN);
    CHECK_EQ(rl_menu_tick(&r, 394), -1);
    CHECK_EQ(rl_menu_tick(&r, 395), RL_MENU_DOWN);
    CHECK_EQ(rl_menu_tick(&r, 469), -1);
    CHECK_EQ(rl_menu_tick(&r, 470), RL_MENU_DOWN);
    CHECK_EQ(rl_menu_press(&r, RL_MENU_LEFT, 2, 500), RL_MENU_LEFT);
    rl_menu_release(&r, 1);
    CHECK_EQ(rl_menu_tick(&r, 545), -1);
    CHECK_EQ(rl_menu_tick(&r, 885), RL_MENU_LEFT);
    rl_menu_release(&r, 2);
    CHECK_EQ(rl_menu_tick(&r, 1000), -1);
    CHECK_EQ(rl_menu_press(&r, RL_MENU_RIGHT, 3, 1010), RL_MENU_RIGHT);
    CHECK_EQ(rl_menu_press(&r, RL_MENU_ACCEPT, 4, 1050), RL_MENU_ACCEPT);
    CHECK_EQ(rl_menu_tick(&r, 2000), -1);
}

TEST(menu_stick_hysteresis_preserves_the_deadline_and_rearms_at_rest)
{
    rl_menu_repeat r = { 0 };
    CHECK_EQ(rl_menu_stick(&r, 1, 0, 19000, 0), -1);
    CHECK_EQ(rl_menu_stick(&r, 1, 0, 21000, 10), RL_MENU_DOWN);
    CHECK_EQ(rl_menu_stick(&r, 1, 0, 19000, 50), -1);
    CHECK_EQ(rl_menu_stick(&r, 1, 0, 22000, 70), -1);
    CHECK_EQ(rl_menu_tick(&r, 395), RL_MENU_DOWN);
    CHECK_EQ(rl_menu_stick(&r, 1, 0, -32768, 400), RL_MENU_UP);
    CHECK_EQ(rl_menu_tick(&r, 470), -1);
    CHECK_EQ(rl_menu_stick(&r, 1, 0, -11000, 500), -1);
    CHECK_EQ(rl_menu_tick(&r, 1000), -1);
    CHECK_EQ(rl_menu_stick(&r, 1, 32767, 0, 1010), RL_MENU_RIGHT);
}
