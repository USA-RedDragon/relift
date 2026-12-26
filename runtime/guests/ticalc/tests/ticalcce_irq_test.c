/**
 * @file ticalcce_irq_test.c
 * @brief The CE interrupt controller. Expected values from WikiTI 84PCE:Ports:5000.
 */
#include "runner.h"
#include "ticalcce_irq.h"

static ticalcce_irq q;

static uint32_t rd32(unsigned off)
{
    return (uint32_t)ticalcce_irq_read(&q, off) | (uint32_t)ticalcce_irq_read(&q, off + 1) << 8 | (uint32_t)ticalcce_irq_read(&q, off + 2) << 16 | (uint32_t)ticalcce_irq_read(&q, off + 3) << 24;
}

static void wr32(unsigned off, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++)
        ticalcce_irq_write(&q, off + i, (uint8_t)(v >> (8 * i)));
}

TEST(ce_irq_reset_values_and_ids)
{
    ticalcce_irq_init(&q);
    CHECK_EQ(rd32(0x04), 0x3011);
    CHECK_EQ(rd32(0x0C), 0x19);
    CHECK_EQ(rd32(0x10), 0);
    CHECK_EQ(rd32(0x50), 0x00010900);
    CHECK_EQ(ticalcce_irq_read(&q, 0x54), 22);
    CHECK_EQ(ticalcce_irq_read(&q, 0x55), 22);
    CHECK(!ticalcce_irq_line(&q));
}

TEST(ce_irq_unlatched_source_follows_the_line)
{
    ticalcce_irq_init(&q);
    wr32(0x04, 1u << TICALCCE_IRQ_KEYPAD);
    ticalcce_irq_set_line(&q, TICALCCE_IRQ_KEYPAD, true);
    CHECK(ticalcce_irq_line(&q));
    CHECK_EQ(rd32(0x00), 1u << TICALCCE_IRQ_KEYPAD);
    CHECK_EQ(rd32(0x14), 1u << TICALCCE_IRQ_KEYPAD);
    wr32(0x08, 0xFFFFFFFF);
    CHECK(ticalcce_irq_line(&q));
    ticalcce_irq_set_line(&q, TICALCCE_IRQ_KEYPAD, false);
    CHECK(!ticalcce_irq_line(&q));
}

TEST(ce_irq_latched_source_holds_until_acknowledged)
{
    ticalcce_irq_init(&q);
    wr32(0x04, 2);
    wr32(0x0C, 2);
    ticalcce_irq_set_line(&q, TICALCCE_IRQ_TIMER1, true);
    ticalcce_irq_set_line(&q, TICALCCE_IRQ_TIMER1, false);
    CHECK(ticalcce_irq_line(&q));
    CHECK_EQ(rd32(0x00) & 2, 2);
    wr32(0x08, 2);
    CHECK(!ticalcce_irq_line(&q));
    CHECK_EQ(rd32(0x00) & 2, 0);
}

TEST(ce_irq_mask_hides_the_masked_status)
{
    ticalcce_irq_init(&q);
    wr32(0x04, 0);
    ticalcce_irq_set_line(&q, TICALCCE_IRQ_TIMER2, true);
    CHECK_EQ(rd32(0x00) & 4, 4);
    CHECK_EQ(rd32(0x14), 0);
    CHECK(!ticalcce_irq_line(&q));
    wr32(0x04, 4);
    CHECK(ticalcce_irq_line(&q));
}

TEST(ce_irq_invert_latches_a_falling_edge)
{
    ticalcce_irq_init(&q);
    wr32(0x04, 1);
    wr32(0x10, 1);
    CHECK_EQ(rd32(0x00) & 1, 1);
    wr32(0x08, 1);
    CHECK_EQ(rd32(0x00) & 1, 0);
    ticalcce_irq_set_line(&q, TICALCCE_IRQ_ON, true);
    CHECK_EQ(rd32(0x00) & 1, 0);
    ticalcce_irq_set_line(&q, TICALCCE_IRQ_ON, false);
    CHECK_EQ(rd32(0x00) & 1, 1);
    wr32(0x08, 1);
    CHECK_EQ(rd32(0x00) & 1, 0);
}

TEST(ce_irq_second_bank_does_not_raise_the_cpu_line)
{
    ticalcce_irq_init(&q);
    wr32(0x04, 0);
    wr32(0x24, 1);
    ticalcce_irq_set_line(&q, TICALCCE_IRQ_ON, true);
    CHECK_EQ(rd32(0x20) & 1, 1);
    CHECK_EQ(rd32(0x34) & 1, 1);
    CHECK(!ticalcce_irq_line(&q));
}

TEST(ce_irq_registers_keep_only_22_bits_and_ignore_read_only_writes)
{
    ticalcce_irq_init(&q);
    wr32(0x04, 0xFFFFFFFF);
    CHECK_EQ(rd32(0x04), 0x003FFFFF);
    wr32(0x50, 0);
    wr32(0x00, 0xFFFFFFFF);
    CHECK_EQ(rd32(0x50), 0x00010900);
    CHECK_EQ(rd32(0x00) & 1, 0);
}

TEST(ce_irq_pulse_sets_a_latch_without_the_line)
{
    ticalcce_irq_init(&q);
    wr32(0x0C, 1u << TICALCCE_IRQ_OS_TIMER);
    wr32(0x04, 1u << TICALCCE_IRQ_OS_TIMER);
    ticalcce_irq_pulse(&q, TICALCCE_IRQ_OS_TIMER);
    CHECK(ticalcce_irq_line(&q));
    wr32(0x08, 1u << TICALCCE_IRQ_OS_TIMER);
    CHECK(!ticalcce_irq_line(&q));
}
