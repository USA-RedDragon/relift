/**
 * @file ikbd_test.c
 * @brief The IKBD HLE through the keyboard ACIA at 7812.5 baud: the reset
 * response, relative mouse packets, button actions, absolute mode, joystick
 * event and interrogation, time of day, pause and resume, status inquiries
 * and key codes.
 */
#include "fixture.h"

static rl_st m;
static uint64_t now;

static void setup(void)
{
    CHECK_EQ(boot(&m, RL_ST_MODEL_ST, false, false, 512), true);
    now = 1000;
    wr8(&m, ACIA_KBD_CTL, 0x03, now);
    now += 1000;
    wr8(&m, ACIA_KBD_CTL, 0x96, now);
}

static unsigned collect(uint8_t *out, unsigned max, uint64_t span)
{
    unsigned n = 0;
    uint64_t end = now + span;
    while (now < end) {
        now += 100000;
        if (rd8(&m, ACIA_KBD_CTL, now) & 1u) {
            uint8_t b = rd8(&m, ACIA_KBD_DATA, now);
            if (n < max)
                out[n++] = b;
        }
    }
    return n;
}

static void send(const uint8_t *b, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        while (!(rd8(&m, ACIA_KBD_CTL, now) & 2u))
            now += 100000;
        wr8(&m, ACIA_KBD_DATA, b[i], now);
        now += 2 * RL_IKBD_BYTE_NS;
    }
}

#define SEND(...)                                                                  \
    do {                                                                           \
        const uint8_t seq_[] = {__VA_ARGS__};                                      \
        send(seq_, sizeof seq_);                                                   \
    } while (0)

static void reset_and_settle(void)
{
    uint8_t b[8];
    SEND(0x80, 0x01);
    unsigned n = collect(b, 8, 60 * MS);
    CHECK_EQ(n, 1u);
    CHECK_EQ(b[0], 0xF1);
}

TEST(reset_command_answers_f1_after_the_self_test)
{
    setup();
    uint8_t b[8];
    unsigned n = collect(b, 8, 60 * MS);
    CHECK_EQ(n, 1u);
    CHECK_EQ(b[0], 0xF1);
    SEND(0x80, 0x01);
    uint8_t c[8];
    CHECK_EQ(collect(c, 8, 5 * MS), 0u);
    CHECK_EQ(collect(c, 8, 60 * MS), 1u);
    CHECK_EQ(c[0], 0xF1);
    rl_st_free(&m);
}

TEST(command_bytes_take_one_byte_time_each)
{
    setup();
    reset_and_settle();
    uint64_t before = now;
    SEND(0x87);
    uint8_t b[16];
    unsigned n = collect(b, 16, 20 * MS);
    CHECK_EQ(n, 8u);
    CHECK_EQ(b[0], 0xF6);
    CHECK_EQ(b[1], 0x07);
    CHECK(now - before >= RL_IKBD_BYTE_NS);
    rl_st_free(&m);
}

TEST(relative_mouse_packet)
{
    setup();
    reset_and_settle();
    rl_st_mouse_move(&m, now, 5, -3);
    uint8_t b[8];
    CHECK_EQ(collect(b, 8, 20 * MS), 3u);
    CHECK_EQ(b[0], 0xF8);
    CHECK_EQ(b[1], 5);
    CHECK_EQ(b[2], 0xFD);
    rl_st_mouse_buttons(&m, now, RL_IKBD_BUTTON_LEFT);
    CHECK_EQ(collect(b, 8, 20 * MS), 3u);
    CHECK_EQ(b[0], 0xFA);
    CHECK_EQ(b[1], 0);
    CHECK_EQ(b[2], 0);
    rl_st_mouse_buttons(&m, now, RL_IKBD_BUTTON_LEFT | RL_IKBD_BUTTON_RIGHT);
    CHECK_EQ(collect(b, 8, 20 * MS), 3u);
    CHECK_EQ(b[0], 0xFB);
    rl_st_free(&m);
}

TEST(large_motion_splits_into_packets)
{
    setup();
    reset_and_settle();
    rl_st_mouse_move(&m, now, 300, 0);
    uint8_t b[16];
    unsigned n = collect(b, 16, 40 * MS);
    CHECK_EQ(n, 9u);
    CHECK_EQ(b[1], 127);
    CHECK_EQ(b[4], 127);
    CHECK_EQ(b[7], 46);
    rl_st_free(&m);
}

TEST(mouse_threshold_holds_small_moves_back)
{
    setup();
    reset_and_settle();
    SEND(0x0B, 4, 4);
    rl_st_mouse_move(&m, now, 2, 0);
    uint8_t b[8];
    CHECK_EQ(collect(b, 8, 10 * MS), 0u);
    rl_st_mouse_move(&m, now, 2, 0);
    CHECK_EQ(collect(b, 8, 10 * MS), 3u);
    CHECK_EQ(b[1], 4);
    rl_st_free(&m);
}

TEST(mouse_disable_and_pause_resume)
{
    setup();
    reset_and_settle();
    SEND(0x12);
    rl_st_mouse_move(&m, now, 5, 5);
    uint8_t b[8];
    CHECK_EQ(collect(b, 8, 10 * MS), 0u);
    SEND(0x08);
    SEND(0x13);
    rl_st_key(&m, now, 0x1E, true);
    CHECK_EQ(collect(b, 8, 10 * MS), 0u);
    SEND(0x11);
    CHECK_EQ(collect(b, 8, 10 * MS), 1u);
    CHECK_EQ(b[0], 0x1E);
    rl_st_free(&m);
}

TEST(key_make_and_break_codes)
{
    setup();
    reset_and_settle();
    rl_st_key(&m, now, 0x39, true);
    rl_st_key(&m, now, 0x39, false);
    uint8_t b[4];
    CHECK_EQ(collect(b, 4, 10 * MS), 2u);
    CHECK_EQ(b[0], 0x39);
    CHECK_EQ(b[1], 0xB9);
    rl_st_free(&m);
}

TEST(joystick_event_mode_and_interrogation)
{
    setup();
    reset_and_settle();
    rl_st_joystick(&m, now, 1, RL_IKBD_JOY_FIRE | RL_IKBD_JOY_LEFT);
    uint8_t b[8];
    CHECK_EQ(collect(b, 8, 10 * MS), 2u);
    CHECK_EQ(b[0], 0xFF);
    CHECK_EQ(b[1], 0x84);
    rl_st_joystick(&m, now, 0, RL_IKBD_JOY_UP);
    CHECK_EQ(collect(b, 8, 10 * MS), 2u);
    CHECK_EQ(b[0], 0xFE);
    CHECK_EQ(b[1], 0x01);
    SEND(0x15);
    rl_st_joystick(&m, now, 0, 0);
    CHECK_EQ(collect(b, 8, 10 * MS), 0u);
    SEND(0x16);
    CHECK_EQ(collect(b, 8, 10 * MS), 3u);
    CHECK_EQ(b[0], 0xFD);
    CHECK_EQ(b[1], 0x00);
    CHECK_EQ(b[2], 0x84);
    rl_st_free(&m);
}

TEST(absolute_mouse_mode_position_and_report)
{
    setup();
    reset_and_settle();
    SEND(0x09, 0x01, 0x40, 0x00, 0xC8);
    SEND(0x0E, 0x00, 0x00, 0x10, 0x00, 0x20);
    SEND(0x0C, 1, 1);
    rl_st_mouse_move(&m, now, 10, 4);
    uint8_t b[8];
    CHECK_EQ(collect(b, 8, 10 * MS), 0u);
    SEND(0x0D);
    CHECK_EQ(collect(b, 8, 10 * MS), 6u);
    CHECK_EQ(b[0], 0xF7);
    CHECK_EQ((b[2] << 8) | b[3], 0x1A);
    CHECK_EQ((b[4] << 8) | b[5], 0x1C);
    rl_st_mouse_move(&m, now, 1000, 0);
    SEND(0x0D);
    CHECK_EQ(collect(b, 8, 10 * MS), 6u);
    CHECK_EQ((b[2] << 8) | b[3], 0x140);
    rl_st_free(&m);
}

TEST(mouse_keycode_mode_emits_arrow_scancodes)
{
    setup();
    reset_and_settle();
    SEND(0x0A, 2, 2);
    rl_st_mouse_move(&m, now, 4, -2);
    uint8_t b[16];
    unsigned n = collect(b, 16, 20 * MS);
    CHECK_EQ(n, 6u);
    CHECK_EQ(b[0], 0x4D);
    CHECK_EQ(b[1], 0xCD);
    CHECK_EQ(b[2], 0x4D);
    CHECK_EQ(b[4], 0x48);
    CHECK_EQ(b[5], 0xC8);
    rl_st_free(&m);
}

TEST(time_of_day_set_and_read_advances_per_second)
{
    setup();
    reset_and_settle();
    SEND(0x1B, 0x26, 0x12, 0x31, 0x23, 0x59, 0x58);
    uint64_t t0 = now;
    uint8_t b[8];
    SEND(0x1C);
    CHECK_EQ(collect(b, 8, 10 * MS), 7u);
    CHECK_EQ(b[0], 0xFC);
    CHECK_EQ(b[6], 0x58);
    now = t0 + 2 * 1000000000ull + 5 * MS;
    SEND(0x1C);
    CHECK_EQ(collect(b, 8, 10 * MS), 7u);
    CHECK_EQ(b[1], 0x27);
    CHECK_EQ(b[2], 0x01);
    CHECK_EQ(b[3], 0x01);
    CHECK_EQ(b[4], 0x00);
    CHECK_EQ(b[5], 0x00);
    CHECK_EQ(b[6], 0x00);
    rl_st_free(&m);
}

TEST(status_inquiries_report_the_set_parameters)
{
    setup();
    reset_and_settle();
    SEND(0x0B, 3, 5);
    SEND(0x8B);
    uint8_t b[8];
    CHECK_EQ(collect(b, 8, 10 * MS), 8u);
    CHECK_EQ(b[0], 0xF6);
    CHECK_EQ(b[1], 0x0B);
    CHECK_EQ(b[2], 3);
    CHECK_EQ(b[3], 5);
    SEND(0x07, 0x05);
    SEND(0x87);
    CHECK_EQ(collect(b, 8, 10 * MS), 8u);
    CHECK_EQ(b[1], 0x07);
    CHECK_EQ(b[2], 0x05);
    rl_st_free(&m);
}

TEST(unknown_command_bytes_are_ignored)
{
    setup();
    reset_and_settle();
    SEND(0x55, 0x66);
    rl_st_mouse_move(&m, now, 1, 1);
    uint8_t b[8];
    CHECK_EQ(collect(b, 8, 10 * MS), 3u);
    CHECK_EQ(b[0], 0xF8);
    rl_st_free(&m);
}
