/**
 * @file ticalc68_keypad_test.c
 * @brief The 68000 keyboard matrix. Expected values from J89hw.txt (KEYBOARD
 * MATRIX, ports 600018, 60001A, 60001B) and the TIGCC kbd.h tables.
 */
#include "runner.h"
#include "ticalc68_keypad.h"

static ticalc68_keypad k;

static uint8_t code89(const char *name)
{
    uint8_t c = 0xFF;
    ticalc68_keypad_find(TICALC68_89, name, &c);
    return c;
}

TEST(the_ti89_matrix_puts_catalog_on_mask_bit_3_and_row_bit_6)
{
    ticalc68_keypad_init(&k, TICALC68_89);
    CHECK_EQ(code89("CATLG"), 3 * 8 + 6);
    ticalc68_keypad_set(&k, 0xFFF7, code89("CATLG"), true);
    CHECK_EQ(ticalc68_keypad_read(&k, 0xFFF7), 0xBF);
    CHECK_EQ(ticalc68_keypad_read(&k, 0xFFFF), 0xFF);
    CHECK_EQ(ticalc68_keypad_read(&k, 0x0000), 0xBF);
}

TEST(corner_keys_of_the_ti89_match_the_page)
{
    ticalc68_keypad_init(&k, TICALC68_89);
    CHECK_EQ(code89("ESC"), 6 * 8 + 0);
    CHECK_EQ(code89("F1"), 5 * 8 + 7);
    CHECK_EQ(code89("alpha"), 0 * 8 + 7);
    CHECK_EQ(code89("up"), 0 * 8 + 0);
    CHECK_EQ(code89("ENTER"), 1 * 8 + 0);
    CHECK_EQ(code89("|"), 5 * 8 + 3);
    CHECK_EQ(code89("BckSpc"), 2 * 8 + 6);
    CHECK_EQ(code89("0"), 4 * 8 + 0);
}

TEST(a_masked_column_does_not_read)
{
    ticalc68_keypad_init(&k, TICALC68_89);
    ticalc68_keypad_set(&k, 0, code89("ENTER"), true);
    CHECK_EQ(ticalc68_keypad_read(&k, 0x007F), 0xFF);
    CHECK_EQ(ticalc68_keypad_read(&k, 0x007B), 0xFF);
    CHECK_EQ(ticalc68_keypad_read(&k, 0x007D), 0xFE);
    ticalc68_keypad_set(&k, 0, code89("ENTER"), false);
    CHECK_EQ(ticalc68_keypad_read(&k, 0x0000), 0xFF);
}

TEST(three_corners_of_a_rectangle_make_the_fourth_read_pressed)
{
    ticalc68_keypad_init(&k, TICALC68_89);
    ticalc68_keypad_set(&k, 0, code89("F1"), true);
    ticalc68_keypad_set(&k, 0, code89("F2"), true);
    ticalc68_keypad_set(&k, 0, code89("MODE"), true);
    CHECK_EQ(ticalc68_keypad_read(&k, (uint16_t)~(1u << 5)) & 0x40, 0);
    ticalc68_keypad_set(&k, 0, code89("MODE"), false);
    CHECK_EQ(ticalc68_keypad_read(&k, (uint16_t)~(1u << 5)) & 0x40, 0x40);
}

TEST(the_first_unmasked_key_pressed_raises_level_2_once)
{
    ticalc68_keypad_init(&k, TICALC68_89);
    uint16_t mask = (uint16_t)~(1u << 4);
    CHECK(!ticalc68_keypad_set(&k, mask, code89("ENTER"), true));
    CHECK(ticalc68_keypad_set(&k, mask, code89("0"), true));
    CHECK(!ticalc68_keypad_set(&k, mask, code89("1"), true));
    ticalc68_keypad_set(&k, mask, code89("0"), false);
    ticalc68_keypad_set(&k, mask, code89("1"), false);
    CHECK(ticalc68_keypad_set(&k, mask, code89("1"), true));
}

TEST(the_92_plus_matrix_has_ten_mask_columns)
{
    uint8_t c = 0;
    ticalc68_keypad_init(&k, TICALC68_92P);
    CHECK_EQ(ticalc68_keypad_columns(TICALC68_92P), 10);
    CHECK_EQ(ticalc68_keypad_columns(TICALC68_V200), 10);
    CHECK_EQ(ticalc68_keypad_columns(TICALC68_89T), 7);
    CHECK(ticalc68_keypad_find(TICALC68_92P, "ENTER1", &c));
    CHECK_EQ(c, 9 * 8 + 1);
    CHECK(ticalc68_keypad_find(TICALC68_V200, "Q", &c));
    CHECK_EQ(c, 9 * 8 + 3);
    CHECK(!ticalc68_keypad_find(TICALC68_89, "ENTER1", &c));
    CHECK(!ticalc68_keypad_find(TICALC68_92P, "CATLG", &c));
    ticalc68_keypad_set(&k, 0, 9 * 8 + 1, true);
    CHECK_EQ(ticalc68_keypad_read(&k, 0x0000), 0xFD);
    CHECK_EQ(ticalc68_keypad_read(&k, 0x0200), 0xFF);
    CHECK_EQ(ticalc68_keypad_read(&k, (uint16_t)~(1u << 9)), 0xFD);
}

TEST(names_follow_the_codes_and_empty_cells_have_none)
{
    CHECK(!strcmp(ticalc68_keypad_name(TICALC68_89, 3 * 8 + 6), "CATLG"));
    CHECK(ticalc68_keypad_name(TICALC68_89, 7 * 8) == NULL);
    CHECK(ticalc68_keypad_name(TICALC68_89, 6 * 8 + 1) == NULL);
    CHECK(!strcmp(ticalc68_keypad_name(TICALC68_V200, 0), "2nd"));
    CHECK(!strcmp(ticalc68_keypad_name(TICALC68_92P, 7), "Down"));
    CHECK(ticalc68_keypad_name(TICALC68_92P, 1 * 8 + 0) == NULL);
}

TEST(the_on_key_is_outside_the_matrix_and_reads_zero_in_bit_1_while_down)
{
    ticalc68_keypad_init(&k, TICALC68_89);
    CHECK_EQ(ticalc68_keypad_on_read(&k), 0x02);
    CHECK(ticalc68_keypad_set_on(&k, true));
    CHECK(!ticalc68_keypad_set_on(&k, true));
    CHECK_EQ(ticalc68_keypad_on_read(&k), 0x00);
    CHECK_EQ(ticalc68_keypad_read(&k, 0x0000), 0xFF);
    CHECK(!ticalc68_keypad_set_on(&k, false));
    CHECK_EQ(ticalc68_keypad_on_read(&k), 0x02);
}
