/**
 * @file keypad_test.c
 * @brief The keypad. Expected values from WikiTI 83Plus:Ports:01 (key map,
 * reset, ghosting example with F7, keys 2 3 6 and group FB).
 */
#include "runner.h"
#include "ticalc_keypad.h"

static ticalc_keypad k;

TEST(nothing_selected_reads_ff)
{
    ticalc_keypad_init(&k);
    ticalc_keypad_set(&k, TICALC_KEY_ENTER, true);
    CHECK_EQ(ticalc_keypad_read(&k), 0xFF);
}

TEST(group_1_enter_reads_bit_0_low_with_mask_fd)
{
    ticalc_keypad_init(&k);
    ticalc_keypad_set(&k, TICALC_KEY_ENTER, true);
    ticalc_keypad_write(&k, 0xFD);
    CHECK_EQ(ticalc_keypad_read(&k), 0xFE);
    ticalc_keypad_set(&k, TICALC_KEY_ENTER, false);
    CHECK_EQ(ticalc_keypad_read(&k), 0xFF);
}

TEST(example_left_arrow_in_group_0_is_bit_1)
{
    ticalc_keypad_init(&k);
    ticalc_keypad_write(&k, 0xFF);
    ticalc_keypad_write(&k, 0xFE);
    ticalc_keypad_set(&k, TICALC_KEY_LEFT, true);
    CHECK_EQ(ticalc_keypad_read(&k) & 2, 0);
}

TEST(selecting_adds_groups_and_ff_resets)
{
    ticalc_keypad_init(&k);
    ticalc_keypad_set(&k, TICALC_KEY_DOWN, true);
    ticalc_keypad_set(&k, TICALC_KEY_GRAPH, true);
    ticalc_keypad_write(&k, 0xFE);
    ticalc_keypad_write(&k, 0xBF);
    CHECK_EQ(ticalc_keypad_read(&k), 0xFE);
    ticalc_keypad_write(&k, 0xFF);
    CHECK_EQ(ticalc_keypad_read(&k), 0xFF);
}

TEST(key_table_spot_checks)
{
    CHECK_EQ(TICALC_KEY_2ND, 0x65);
    CHECK_EQ(TICALC_KEY_DEL, 0x67);
    CHECK_EQ(TICALC_KEY_NEG, 0x20);
    CHECK_EQ(TICALC_KEY_STAT, 0x37);
    CHECK_EQ(TICALC_KEY_ALPHA, 0x57);
    CHECK_EQ(TICALC_KEY_CLEAR, 0x16);
}

TEST(ghosting_shows_the_5_key_with_2_3_6_pressed_and_f7_selected)
{
    ticalc_keypad_init(&k);
    ticalc_keypad_set(&k, TICALC_KEY_2, true);
    ticalc_keypad_set(&k, TICALC_KEY_3, true);
    ticalc_keypad_set(&k, TICALC_KEY_6, true);
    ticalc_keypad_write(&k, 0xF7);
    CHECK_EQ(ticalc_keypad_read(&k) & 0x04, 0);
}

TEST(two_keys_never_ghost_in_the_other_group)
{
    ticalc_keypad_init(&k);
    ticalc_keypad_set(&k, TICALC_KEY_2, true);
    ticalc_keypad_set(&k, TICALC_KEY_3, true);
    ticalc_keypad_write(&k, 0xF7);
    CHECK_EQ(ticalc_keypad_read(&k), 0xFD);
}
