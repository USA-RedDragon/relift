/**
 * @file pic_test.c
 * @brief The i8259A pair: initialisation, masks, the cascade, priority
 * rotation, AEOI, special mask, poll and level triggering.
 */
#include "pic.h"
#include "runner.h"

static rl_pc98_pic pic;

static void init_pair(void)
{
    rl_pc98_pic_reset(&pic);
    rl_pc98_pic_write0(&pic, 0, 0x11);
    rl_pc98_pic_write1(&pic, 0, 0x08);
    rl_pc98_pic_write1(&pic, 0, 0x80);
    rl_pc98_pic_write1(&pic, 0, 0x1D);
    rl_pc98_pic_write1(&pic, 0, 0x00);
    rl_pc98_pic_write0(&pic, 1, 0x11);
    rl_pc98_pic_write1(&pic, 1, 0x10);
    rl_pc98_pic_write1(&pic, 1, 0x07);
    rl_pc98_pic_write1(&pic, 1, 0x09);
    rl_pc98_pic_write1(&pic, 1, 0x00);
}

TEST(pic_icw_sequence_sets_vectors_and_clears_masks)
{
    rl_pc98_pic_reset(&pic);
    CHECK_EQ(rl_pc98_pic_read1(&pic, 0), 0xFF);
    init_pair();
    CHECK_EQ(pic.chip[0].icw[1], 0x08);
    CHECK_EQ(pic.chip[0].icw[2], 0x80);
    CHECK_EQ(pic.chip[1].icw[1], 0x10);
    CHECK_EQ(pic.chip[1].icw[2], 0x07);
    CHECK_EQ(pic.chip[0].write_icw, 0);
    CHECK_EQ(rl_pc98_pic_read1(&pic, 0), 0x00);
    rl_pc98_pic_write1(&pic, 0, 0xA5);
    CHECK_EQ(rl_pc98_pic_read1(&pic, 0), 0xA5);
}

TEST(pic_icw4_skipped_without_ic4)
{
    rl_pc98_pic_reset(&pic);
    rl_pc98_pic_write0(&pic, 0, 0x10);
    rl_pc98_pic_write1(&pic, 0, 0x20);
    rl_pc98_pic_write1(&pic, 0, 0x80);
    CHECK_EQ(pic.chip[0].write_icw, 0);
    rl_pc98_pic_write1(&pic, 0, 0x33);
    CHECK_EQ(rl_pc98_pic_read1(&pic, 0), 0x33);
}

TEST(pic_bios_defaults_match_the_pc98_sequence)
{
    rl_pc98_pic_bios_defaults(&pic);
    CHECK_EQ(rl_pc98_pic_read1(&pic, 0), 0x7D);
    CHECK_EQ(rl_pc98_pic_read1(&pic, 1), 0x71);
    rl_pc98_pic_raise(&pic, 1);
    CHECK(rl_pc98_pic_pending(&pic));
    CHECK_EQ(rl_pc98_pic_acknowledge(&pic).vector, 0x09);
}

TEST(pic_acknowledge_returns_vector_and_moves_to_service)
{
    init_pair();
    rl_pc98_pic_raise(&pic, 3);
    CHECK_EQ(rl_pc98_pic_read0(&pic, 0), 0x08);
    CHECK(rl_pc98_pic_pending(&pic));
    rl_pc98_pic_ack a = rl_pc98_pic_acknowledge(&pic);
    CHECK_EQ(a.line, 3);
    CHECK_EQ(a.vector, 0x0B);
    CHECK_EQ(pic.chip[0].irr, 0);
    CHECK_EQ(pic.chip[0].isr, 0x08);
    CHECK(!rl_pc98_pic_pending(&pic));
}

TEST(pic_mask_blocks_and_unmask_releases)
{
    init_pair();
    rl_pc98_pic_write1(&pic, 0, 0x04);
    rl_pc98_pic_raise(&pic, 2);
    CHECK(!rl_pc98_pic_pending(&pic));
    rl_pc98_pic_write1(&pic, 0, 0x00);
    CHECK(rl_pc98_pic_pending(&pic));
    CHECK_EQ(rl_pc98_pic_acknowledge(&pic).vector, 0x0A);
}

TEST(pic_priority_lowest_line_first_and_nesting)
{
    init_pair();
    rl_pc98_pic_raise(&pic, 4);
    CHECK_EQ(rl_pc98_pic_acknowledge(&pic).line, 4);
    rl_pc98_pic_raise(&pic, 6);
    CHECK(!rl_pc98_pic_pending(&pic));
    rl_pc98_pic_raise(&pic, 1);
    CHECK(rl_pc98_pic_pending(&pic));
    CHECK_EQ(rl_pc98_pic_acknowledge(&pic).line, 1);
    CHECK_EQ(pic.chip[0].isr, 0x12);
    rl_pc98_pic_write0(&pic, 0, 0x20);
    CHECK_EQ(pic.chip[0].isr, 0x10);
    rl_pc98_pic_write0(&pic, 0, 0x20);
    CHECK_EQ(pic.chip[0].isr, 0x00);
    CHECK(rl_pc98_pic_pending(&pic));
    CHECK_EQ(rl_pc98_pic_acknowledge(&pic).line, 6);
}

TEST(pic_specific_eoi_clears_only_its_level)
{
    init_pair();
    rl_pc98_pic_raise(&pic, 5);
    rl_pc98_pic_acknowledge(&pic);
    rl_pc98_pic_raise(&pic, 2);
    rl_pc98_pic_acknowledge(&pic);
    CHECK_EQ(pic.chip[0].isr, 0x24);
    rl_pc98_pic_write0(&pic, 0, 0x60 | 5);
    CHECK_EQ(pic.chip[0].isr, 0x04);
}

TEST(pic_cascade_slave_through_master_ir7)
{
    init_pair();
    rl_pc98_pic_raise(&pic, 8 + 2);
    CHECK(rl_pc98_pic_pending(&pic));
    rl_pc98_pic_ack a = rl_pc98_pic_acknowledge(&pic);
    CHECK_EQ(a.line, 10);
    CHECK_EQ(a.vector, 0x12);
    CHECK_EQ(pic.chip[0].isr, 0x80);
    CHECK_EQ(pic.chip[1].isr, 0x04);
    rl_pc98_pic_raise(&pic, 8 + 1);
    CHECK(rl_pc98_pic_pending(&pic));
    CHECK_EQ(rl_pc98_pic_acknowledge(&pic).vector, 0x11);
    rl_pc98_pic_raise(&pic, 8 + 5);
    CHECK(!rl_pc98_pic_pending(&pic));
    rl_pc98_pic_write0(&pic, 1, 0x20);
    rl_pc98_pic_write0(&pic, 1, 0x20);
    rl_pc98_pic_write0(&pic, 0, 0x20);
    CHECK_EQ(pic.chip[0].isr, 0x00);
    CHECK(rl_pc98_pic_pending(&pic));
    CHECK_EQ(rl_pc98_pic_acknowledge(&pic).vector, 0x15);
}

TEST(pic_master_line_preempts_slave_in_service)
{
    init_pair();
    rl_pc98_pic_raise(&pic, 8);
    rl_pc98_pic_acknowledge(&pic);
    rl_pc98_pic_raise(&pic, 3);
    CHECK(rl_pc98_pic_pending(&pic));
    CHECK_EQ(rl_pc98_pic_acknowledge(&pic).line, 3);
}

TEST(pic_slave_masked_hides_cascade_request)
{
    init_pair();
    rl_pc98_pic_write1(&pic, 1, 0xFF);
    rl_pc98_pic_raise(&pic, 9);
    CHECK(!rl_pc98_pic_pending(&pic));
    rl_pc98_pic_write1(&pic, 1, 0x02);
    CHECK(!rl_pc98_pic_pending(&pic));
    rl_pc98_pic_write1(&pic, 1, 0x00);
    CHECK(rl_pc98_pic_pending(&pic));
}

TEST(pic_spurious_acknowledge_gives_irq7_vector)
{
    init_pair();
    rl_pc98_pic_ack a = rl_pc98_pic_acknowledge(&pic);
    CHECK_EQ(a.line, -1);
    CHECK_EQ(a.vector, 0x0F);
}

TEST(pic_rotate_on_specific_eoi_changes_priority)
{
    init_pair();
    rl_pc98_pic_raise(&pic, 2);
    rl_pc98_pic_acknowledge(&pic);
    rl_pc98_pic_write0(&pic, 0, 0xE0 | 2);
    CHECK_EQ(pic.chip[0].pry, 3);
    CHECK_EQ(pic.chip[0].isr, 0);
    rl_pc98_pic_raise(&pic, 1);
    rl_pc98_pic_raise(&pic, 4);
    CHECK_EQ(rl_pc98_pic_acknowledge(&pic).line, 4);
    rl_pc98_pic_write0(&pic, 0, 0x20);
    CHECK_EQ(rl_pc98_pic_acknowledge(&pic).line, 1);
}

TEST(pic_rotate_on_nonspecific_eoi)
{
    init_pair();
    rl_pc98_pic_raise(&pic, 5);
    rl_pc98_pic_acknowledge(&pic);
    rl_pc98_pic_write0(&pic, 0, 0xA0);
    CHECK_EQ(pic.chip[0].pry, 6);
    CHECK_EQ(pic.chip[0].isr, 0);
}

TEST(pic_set_priority_command_rotates_without_eoi)
{
    init_pair();
    rl_pc98_pic_raise(&pic, 5);
    rl_pc98_pic_acknowledge(&pic);
    rl_pc98_pic_write0(&pic, 0, 0xC0 | 5);
    CHECK_EQ(pic.chip[0].pry, 6);
    CHECK_EQ(pic.chip[0].isr, 0x20);
}

TEST(pic_aeoi_leaves_nothing_in_service)
{
    rl_pc98_pic_reset(&pic);
    rl_pc98_pic_write0(&pic, 0, 0x13);
    rl_pc98_pic_write1(&pic, 0, 0x08);
    rl_pc98_pic_write1(&pic, 0, 0x03);
    rl_pc98_pic_write1(&pic, 0, 0x00);
    rl_pc98_pic_raise(&pic, 2);
    CHECK_EQ(rl_pc98_pic_acknowledge(&pic).line, 2);
    CHECK_EQ(pic.chip[0].isr, 0);
    rl_pc98_pic_raise(&pic, 2);
    CHECK(rl_pc98_pic_pending(&pic));
}

TEST(pic_rotate_in_aeoi_mode)
{
    rl_pc98_pic_reset(&pic);
    rl_pc98_pic_write0(&pic, 0, 0x13);
    rl_pc98_pic_write1(&pic, 0, 0x08);
    rl_pc98_pic_write1(&pic, 0, 0x03);
    rl_pc98_pic_write1(&pic, 0, 0x00);
    rl_pc98_pic_write0(&pic, 0, 0x80);
    rl_pc98_pic_raise(&pic, 0);
    rl_pc98_pic_acknowledge(&pic);
    CHECK_EQ(pic.chip[0].pry, 1);
    rl_pc98_pic_write0(&pic, 0, 0x00);
    rl_pc98_pic_raise(&pic, 1);
    rl_pc98_pic_acknowledge(&pic);
    CHECK_EQ(pic.chip[0].pry, 1);
}

TEST(pic_ocw3_selects_irr_or_isr)
{
    init_pair();
    rl_pc98_pic_write1(&pic, 0, 0x01);
    rl_pc98_pic_raise(&pic, 0);
    CHECK_EQ(rl_pc98_pic_read0(&pic, 0), 0x01);
    rl_pc98_pic_write1(&pic, 0, 0x00);
    rl_pc98_pic_acknowledge(&pic);
    rl_pc98_pic_write0(&pic, 0, 0x0B);
    CHECK_EQ(rl_pc98_pic_read0(&pic, 0), 0x01);
    rl_pc98_pic_write0(&pic, 0, 0x0A);
    CHECK_EQ(rl_pc98_pic_read0(&pic, 0), 0x00);
}

TEST(pic_special_mask_lets_lower_levels_through)
{
    init_pair();
    rl_pc98_pic_raise(&pic, 1);
    rl_pc98_pic_acknowledge(&pic);
    rl_pc98_pic_raise(&pic, 4);
    CHECK(!rl_pc98_pic_pending(&pic));
    rl_pc98_pic_write1(&pic, 0, 0x02);
    rl_pc98_pic_write0(&pic, 0, 0x68);
    CHECK(rl_pc98_pic_pending(&pic));
    CHECK_EQ(rl_pc98_pic_acknowledge(&pic).line, 4);
    rl_pc98_pic_write0(&pic, 0, 0x48);
    CHECK(!(pic.chip[0].ocw3 & 0x20));
}

TEST(pic_poll_returns_level_and_acknowledges)
{
    init_pair();
    rl_pc98_pic_raise(&pic, 6);
    rl_pc98_pic_write0(&pic, 0, 0x0C);
    CHECK_EQ(rl_pc98_pic_read0(&pic, 0), 0x86);
    CHECK_EQ(pic.chip[0].isr, 0x40);
    rl_pc98_pic_write0(&pic, 0, 0x0C);
    CHECK_EQ(rl_pc98_pic_read0(&pic, 0), 0x00);
}

TEST(pic_edge_triggers_on_rise_only)
{
    init_pair();
    rl_pc98_pic_set_line(&pic, 3, true);
    CHECK(rl_pc98_pic_pending(&pic));
    rl_pc98_pic_acknowledge(&pic);
    rl_pc98_pic_write0(&pic, 0, 0x20);
    CHECK(!rl_pc98_pic_pending(&pic));
    rl_pc98_pic_set_line(&pic, 3, false);
    rl_pc98_pic_set_line(&pic, 3, true);
    CHECK(rl_pc98_pic_pending(&pic));
}

TEST(pic_level_mode_follows_the_line)
{
    rl_pc98_pic_reset(&pic);
    rl_pc98_pic_write0(&pic, 0, 0x19);
    rl_pc98_pic_write1(&pic, 0, 0x08);
    rl_pc98_pic_write1(&pic, 0, 0x00);
    rl_pc98_pic_write1(&pic, 0, 0x01);
    rl_pc98_pic_write1(&pic, 0, 0x00);
    rl_pc98_pic_set_line(&pic, 2, true);
    CHECK_EQ(rl_pc98_pic_acknowledge(&pic).line, 2);
    rl_pc98_pic_write0(&pic, 0, 0x20);
    CHECK(rl_pc98_pic_pending(&pic));
    rl_pc98_pic_set_line(&pic, 2, false);
    CHECK(!rl_pc98_pic_pending(&pic));
}

TEST(pic_clear_drops_a_latched_request)
{
    init_pair();
    rl_pc98_pic_raise(&pic, 5);
    rl_pc98_pic_clear(&pic, 5);
    CHECK(!rl_pc98_pic_pending(&pic));
}

TEST(pic_reinit_resets_state)
{
    init_pair();
    rl_pc98_pic_raise(&pic, 2);
    rl_pc98_pic_acknowledge(&pic);
    rl_pc98_pic_write0(&pic, 0, 0x11);
    CHECK_EQ(pic.chip[0].isr, 0);
    CHECK_EQ(pic.chip[0].irr, 0);
    CHECK_EQ(pic.chip[0].write_icw, 1);
}
