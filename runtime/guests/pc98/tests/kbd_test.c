/**
 * @file kbd_test.c
 * @brief The keyboard i8251: make and break scan codes, frame timing, the
 * queue, IRQ1, the mode byte and the SBRK reset handshake.
 */
#include "kbd.h"
#include "runner.h"

static rl_pc98_kbd kbd;
static bool irq_level;
static uint64_t irq_ns;

static void on_irq(void *u, bool level, uint64_t ns)
{
    (void)u;
    irq_level = level;
    irq_ns = ns;
}

static void fresh(void)
{
    rl_pc98_kbd_bus bus = { NULL, on_irq };
    irq_level = false;
    rl_pc98_kbd_reset(&kbd, &bus);
}

static uint8_t rd(uint16_t port, uint64_t ns)
{
    uint8_t v = 0xFF;
    rl_pc98_kbd_read(&kbd, port, ns, &v);
    return v;
}

static void init_8251(void)
{
    rl_pc98_kbd_write(&kbd, 0x43, 0x4E, 0);
    rl_pc98_kbd_write(&kbd, 0x43, 0x16, 0);
}

TEST(kbd_power_on_status_has_no_data)
{
    fresh();
    CHECK_EQ(rd(0x43, 0), 0x85);
    CHECK_EQ(rd(0x41, 0), 0xFF);
}

TEST(kbd_make_code_arrives_after_one_frame)
{
    fresh();
    init_8251();
    rl_pc98_kbd_key(&kbd, 0x1D, true, 1000);
    CHECK_EQ(rd(0x43, 1000) & 0x02, 0);
    CHECK(!irq_level);
    CHECK_EQ(rl_pc98_kbd_next_event(&kbd), 1000 + RL_PC98_KBD_FRAME_NS);
    CHECK_EQ(rd(0x43, 1000 + RL_PC98_KBD_FRAME_NS - 1) & 0x02, 0);
    CHECK_EQ(rd(0x43, 1000 + RL_PC98_KBD_FRAME_NS), 0x87);
    CHECK(irq_level);
    CHECK_EQ(irq_ns, 1000 + RL_PC98_KBD_FRAME_NS);
    CHECK_EQ(rd(0x41, 1000 + RL_PC98_KBD_FRAME_NS), 0x1D);
    CHECK(!irq_level);
    CHECK_EQ(rd(0x43, 2000000) & 0x02, 0);
}

TEST(kbd_break_code_has_bit_7_set)
{
    fresh();
    init_8251();
    rl_pc98_kbd_key(&kbd, 0x1D, true, 0);
    CHECK_EQ(rd(0x41, 1000000), 0x1D);
    rl_pc98_kbd_key(&kbd, 0x1D, false, 1000000);
    CHECK_EQ(rd(0x41, 2000000), 0x9D);
}

TEST(kbd_bytes_queue_and_come_one_frame_apart)
{
    fresh();
    init_8251();
    rl_pc98_kbd_key(&kbd, 0x70, true, 0);
    rl_pc98_kbd_key(&kbd, 0x1D, true, 0);
    rl_pc98_kbd_key(&kbd, 0x1D, false, 0);
    uint64_t t = RL_PC98_KBD_FRAME_NS;
    CHECK_EQ(rd(0x41, t), 0x70);
    CHECK_EQ(rd(0x43, t + RL_PC98_KBD_FRAME_NS - 1) & 0x02, 0);
    t += RL_PC98_KBD_FRAME_NS;
    CHECK_EQ(rd(0x41, t), 0x1D);
    t += RL_PC98_KBD_FRAME_NS;
    CHECK_EQ(rd(0x41, t), 0x9D);
    CHECK_EQ(rl_pc98_kbd_next_event(&kbd), UINT64_MAX);
}

TEST(kbd_unread_byte_holds_the_next_one_back)
{
    fresh();
    init_8251();
    rl_pc98_kbd_key(&kbd, 0x02, true, 0);
    rl_pc98_kbd_key(&kbd, 0x03, true, 0);
    CHECK_EQ(rd(0x43, 5000000) & 0x02, 0x02);
    CHECK_EQ(rd(0x41, 5000000), 0x02);
    CHECK_EQ(rd(0x43, 5000000) & 0x02, 0);
    CHECK_EQ(rd(0x43, 5000000 + RL_PC98_KBD_FRAME_NS) & 0x02, 0x02);
    CHECK_EQ(rd(0x41, 5000000 + RL_PC98_KBD_FRAME_NS), 0x03);
}

TEST(kbd_queue_drops_beyond_sixteen)
{
    fresh();
    init_8251();
    for (unsigned i = 0; i < 20; i++)
        rl_pc98_kbd_key(&kbd, (uint8_t)i, true, 0);
    unsigned got = 0;
    uint64_t t = 0;
    for (unsigned i = 0; i < 20; i++) {
        t += RL_PC98_KBD_FRAME_NS;
        if (rd(0x43, t) & 0x02) {
            CHECK_EQ(rd(0x41, t), got);
            got++;
        }
    }
    CHECK_EQ(got, 16);
}

TEST(kbd_first_control_write_is_the_mode_byte)
{
    fresh();
    CHECK(rl_pc98_kbd_write(&kbd, 0x43, 0x4E, 0));
    CHECK_EQ(kbd.mode, 0x4E);
    CHECK(!kbd.expect_mode);
    CHECK(rl_pc98_kbd_write(&kbd, 0x43, 0x16, 0));
    CHECK_EQ(kbd.command, 0x16);
    CHECK(rl_pc98_kbd_write(&kbd, 0x43, 0x40, 0));
    CHECK(kbd.expect_mode);
    CHECK(rl_pc98_kbd_write(&kbd, 0x43, 0x5E, 0));
    CHECK_EQ(kbd.mode, 0x5E);
}

TEST(kbd_sbrk_falling_edge_resets_and_resends_held_keys)
{
    fresh();
    init_8251();
    rl_pc98_kbd_key(&kbd, 0x2A, true, 0);
    rl_pc98_kbd_key(&kbd, 0x1D, true, 0);
    rl_pc98_kbd_key(&kbd, 0x30, true, 0);
    rl_pc98_kbd_key(&kbd, 0x30, false, 0);
    uint64_t t = 10 * RL_PC98_KBD_FRAME_NS;
    unsigned seen = 0;
    while (rd(0x43, t) & 0x02) {
        rd(0x41, t);
        t += RL_PC98_KBD_FRAME_NS;
        seen++;
    }
    CHECK_EQ(seen, 4);
    rl_pc98_kbd_write(&kbd, 0x43, 0x08 | 0x16, t);
    CHECK_EQ(rd(0x43, t) & 0x02, 0);
    rl_pc98_kbd_write(&kbd, 0x43, 0x16, t);
    CHECK_EQ(kbd.command, 0);
    t += RL_PC98_KBD_FRAME_NS;
    CHECK_EQ(rd(0x41, t), 0x1D);
    t += RL_PC98_KBD_FRAME_NS;
    CHECK_EQ(rd(0x41, t), 0x2A);
    t += RL_PC98_KBD_FRAME_NS;
    CHECK_EQ(rd(0x43, t) & 0x02, 0);
}

TEST(kbd_reset_drops_pending_data_and_irq)
{
    fresh();
    init_8251();
    rl_pc98_kbd_key(&kbd, 0x41, true, 0);
    rl_pc98_kbd_key(&kbd, 0x41, false, 0);
    CHECK_EQ(rd(0x43, 1000000) & 0x02, 0x02);
    CHECK(irq_level);
    rl_pc98_kbd_write(&kbd, 0x43, 0x08, 1000000);
    rl_pc98_kbd_write(&kbd, 0x43, 0x00, 1000000);
    CHECK(!irq_level);
    CHECK_EQ(rl_pc98_kbd_next_event(&kbd), UINT64_MAX);
}

TEST(kbd_error_reset_clears_error_flags)
{
    fresh();
    init_8251();
    kbd.status = 0x38;
    CHECK_EQ(rd(0x43, 0) & 0x38, 0x38);
    rl_pc98_kbd_write(&kbd, 0x43, 0x16 | 0x10, 0);
    CHECK_EQ(rd(0x43, 0) & 0x38, 0);
}

TEST(kbd_other_ports_are_not_claimed)
{
    fresh();
    uint8_t v;
    CHECK(!rl_pc98_kbd_read(&kbd, 0x45, 0, &v));
    CHECK(!rl_pc98_kbd_write(&kbd, 0x40, 0, 0));
}
