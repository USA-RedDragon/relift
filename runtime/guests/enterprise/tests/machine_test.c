/**
 * @file machine_test.c
 * @brief Enterprise paging over ROM, RAM, video RAM and empty segments,
 * Dave's interrupts (1 kHz, 50 Hz, 1 Hz, tone generator, VINT on INT1,
 * INT2) with the B4 status bits and latch resets, wait states, keyboard
 * rows, joysticks, cassette, printer and serial bits.
 */
#include <stdlib.h>
#include <string.h>

#include "ep.h"
#include "runner.h"

static uint8_t exos[0x8000];

static void fill_rom(void)
{
    for (size_t i = 0; i < sizeof exos; i++)
        exos[i] = (uint8_t)(i * 7 + 3);
}

TEST(paging_rom_ram_video_and_empty_segments)
{
    fill_rom();
    rl_ep m;
    rl_ep_rom r = {0x00, exos, sizeof exos};
    CHECK(rl_ep_init(&m, RL_EP_128, &r, 1, 0));
    CHECK_EQ(m.ram_size, 0x20000u);
    CHECK_EQ(rl_ep_read(&m, 0x0000, 1), exos[0]);
    CHECK_EQ(rl_ep_read(&m, 0x3FFF, 1), exos[0x3FFF]);
    rl_ep_out(&m, 0x00B1, 0x01, 2);
    CHECK_EQ(rl_ep_in(&m, 0x00B1, 2), 0x01);
    CHECK_EQ(rl_ep_read(&m, 0x4005, 3), exos[0x4005]);
    rl_ep_write(&m, 0x4005, 0x55, 4);
    CHECK_EQ(rl_ep_read(&m, 0x4005, 4), exos[0x4005]);
    rl_ep_out(&m, 0x00B2, 0x02, 5);
    CHECK_EQ(rl_ep_read(&m, 0x8000, 5), 0xFF);
    rl_ep_out(&m, 0x00B2, 0xF7, 5);
    CHECK_EQ(rl_ep_read(&m, 0x8000, 5), 0xFF);
    for (unsigned s = 0xF8; s <= 0xFF; s++) {
        rl_ep_out(&m, 0x00B3, (uint8_t)s, 6);
        rl_ep_write(&m, 0xC123, (uint8_t)(s ^ 0x5A), 6);
    }
    for (unsigned s = 0xF8; s <= 0xFF; s++) {
        rl_ep_out(&m, 0x00B0, (uint8_t)s, 7);
        CHECK_EQ(rl_ep_read(&m, 0x0123, 7), (uint8_t)(s ^ 0x5A));
        CHECK_EQ(rl_ep_physical(&m, 0x0123), ((uint32_t)s << 14) | 0x123u);
    }
    CHECK_EQ(m.nick.vram[0x4123], (uint8_t)(0xFD ^ 0x5A));
    CHECK_EQ(m.nick.vram[0x0123], (uint8_t)(0xFC ^ 0x5A));
    rl_ep_reset(&m, 100);
    CHECK_EQ(rl_ep_in(&m, 0x00B3, 100), 0);
    CHECK_EQ(rl_ep_read(&m, 0xC000, 100), exos[0]);
    rl_ep_free(&m);
}

TEST(paging_ep64_and_bad_sizes)
{
    rl_ep m;
    CHECK(rl_ep_init(&m, RL_EP_64, NULL, 0, 0));
    rl_ep_out(&m, 0x00B0, 0xFB, 1);
    rl_ep_write(&m, 0x0000, 0x12, 1);
    CHECK_EQ(rl_ep_read(&m, 0x0000, 1), 0xFF);
    rl_ep_out(&m, 0x00B0, 0xFC, 1);
    rl_ep_write(&m, 0x0000, 0x12, 1);
    CHECK_EQ(rl_ep_read(&m, 0x0000, 1), 0x12);
    rl_ep_out(&m, 0x00B0, 0x00, 1);
    CHECK_EQ(rl_ep_read(&m, 0x0000, 1), 0xFF);
    rl_ep_free(&m);
    CHECK(!rl_ep_init(&m, RL_EP_64, NULL, 0, 0x5000));
    static uint8_t big[0x4000];
    rl_ep_rom r = {0xFC, big, sizeof big};
    CHECK(!rl_ep_init(&m, RL_EP_64, &r, 1, 0));
}

static uint64_t next_irq(rl_ep *m, uint64_t t, uint64_t limit)
{
    while (t < limit && !rl_ep_int(m, t))
        t = rl_ep_next_event(m, t);
    return t;
}

TEST(int_1khz_latch_divider_and_reset)
{
    rl_ep m;
    CHECK(rl_ep_init(&m, RL_EP_128, NULL, 0, 0));
    rl_ep_out(&m, 0x00B4, 0x01, 0);
    uint64_t t = next_irq(&m, 1, 100000);
    CHECK_EQ(t, (uint64_t)RL_EP_TICK_T);
    CHECK_EQ(rl_ep_in(&m, 0x00B4, t) & 0x03, 0x03);
    rl_ep_out(&m, 0x00B4, 0x03, t);
    CHECK(!rl_ep_int(&m, t));
    CHECK_EQ(rl_ep_in(&m, 0x00B4, t) & 0x03, 0x01);
    uint64_t t2 = next_irq(&m, t + 1, 100000);
    CHECK_EQ(t2 - t, 4000u);
    CHECK_EQ(rl_ep_in(&m, 0x00B4, t2) & 0x03, 0x02);
    rl_ep_out(&m, 0x00B4, 0x00, t2);
    CHECK(!rl_ep_int(&m, t2));
    CHECK_EQ(rl_ep_in(&m, 0x00B4, t2) & 0x02, 0x00);
    CHECK(next_irq(&m, t2 + 1, t2 + 20000) >= t2 + 20000);
    CHECK_EQ(rl_ep_in(&m, 0x00B4, t2 + 20000) & 0x02, 0x00);
    rl_ep_free(&m);
}

TEST(int_50hz_and_1hz)
{
    rl_ep m;
    CHECK(rl_ep_init(&m, RL_EP_128, NULL, 0, 0));
    rl_ep_out(&m, 0x00A7, 0x20, 0);
    rl_ep_out(&m, 0x00B4, 0x03, 20);
    uint64_t t = next_irq(&m, 21, 1000000);
    CHECK_EQ(t, RL_EP_TICK_T + (uint64_t)RL_EP_CPU_HZ / 50u);
    rl_ep_out(&m, 0x00B4, 0x03, t);
    uint64_t t2 = next_irq(&m, t + 1, 1000000);
    CHECK_EQ(t2 - t, (uint64_t)RL_EP_CPU_HZ / 50u);
    rl_ep_out(&m, 0x00B4, 0x0E, t2);
    uint64_t t3 = next_irq(&m, t2 + 1, 10000000);
    CHECK_EQ(t3, RL_EP_TICK_T + (uint64_t)RL_EP_CPU_HZ);
    CHECK_EQ(rl_ep_in(&m, 0x00B4, t3) & 0x0C, 0x08);
    rl_ep_out(&m, 0x00B4, 0x0C, t3);
    CHECK(!rl_ep_int(&m, t3));
    CHECK_EQ(rl_ep_in(&m, 0x00B4, t3) & 0x0C, 0x00);
    rl_ep_free(&m);
}

TEST(int_tone_generator_rate)
{
    rl_ep m;
    CHECK(rl_ep_init(&m, RL_EP_128, NULL, 0, 0));
    unsigned n = 24;
    rl_ep_out(&m, 0x00A0, (uint8_t)n, 0);
    rl_ep_out(&m, 0x00A1, 0, 0);
    rl_ep_out(&m, 0x00A7, 0x01, 0);
    rl_ep_out(&m, 0x00A7, 0x40, 8);
    rl_ep_out(&m, 0x00B4, 0x03, 8);
    uint64_t t = next_irq(&m, 9, 100000);
    rl_ep_out(&m, 0x00B4, 0x03, t);
    uint64_t t2 = next_irq(&m, t + 1, 100000);
    CHECK_EQ(t2 - t, (uint64_t)RL_EP_CPU_HZ / (250000u / (n + 1u)));
    rl_ep_out(&m, 0x00B4, 0x03, t2);
    rl_ep_out(&m, 0x00A7, 0x41, t2);
    CHECK(next_irq(&m, t2 + 1, t2 + 20000) >= t2 + 20000);
    rl_ep_free(&m);
}

TEST(int1_vint_edge_and_int2)
{
    rl_ep m;
    CHECK(rl_ep_init(&m, RL_EP_128, NULL, 0, 0));
    uint8_t *v = m.ram + m.ram_size - 0x10000u;
    memset(v, 0, 0x40);
    v[0x00] = (uint8_t)(256 - 10);
    v[0x01] = 0x02;
    v[0x10] = (uint8_t)(256 - 3);
    v[0x11] = 0x82;
    v[0x20] = (uint8_t)(256 - 3);
    v[0x21] = 0x82;
    v[0x30] = (uint8_t)(256 - 1);
    v[0x31] = 0x03;
    rl_ep_out(&m, 0x0083, 0xC0, 0);
    rl_ep_out(&m, 0x00B4, 0x10, 0);
    uint64_t t = next_irq(&m, 1, 100000);
    CHECK_EQ(t, 10u * RL_NICK_LINE_T);
    CHECK_EQ(rl_ep_in(&m, 0x00B4, t) & 0x30, 0x30);
    rl_ep_out(&m, 0x00B4, 0x30, t);
    CHECK(!rl_ep_int(&m, t + 5u * RL_NICK_LINE_T));
    CHECK_EQ(rl_ep_in(&m, 0x00B4, t + 6u * RL_NICK_LINE_T) & 0x30, 0x00);
    uint64_t t2 = next_irq(&m, t + 1, 100000);
    CHECK_EQ(t2, 27u * RL_NICK_LINE_T);
    rl_ep_out(&m, 0x00B4, 0x70, t2);
    rl_ep_out(&m, 0x00B4, 0x40, t2);
    rl_ep_serial_in(&m, true, false, t2 + 3);
    CHECK(!rl_ep_int(&m, t2 + 3));
    CHECK_EQ(rl_ep_in(&m, 0x00B4, t2 + 3) & 0xC0, 0x40);
    CHECK_EQ(rl_ep_in(&m, 0x00B6, t2 + 3) & 0x30, 0x10);
    rl_ep_serial_in(&m, false, false, t2 + 4);
    CHECK(rl_ep_int(&m, t2 + 4));
    CHECK_EQ(rl_ep_in(&m, 0x00B4, t2 + 4) & 0xC0, 0x80);
    rl_ep_free(&m);
}

TEST(wait_states)
{
    rl_ep m;
    CHECK(rl_ep_init(&m, RL_EP_128, NULL, 0, 0));
    rl_ep_out(&m, 0x00B0, 0x00, 0);
    rl_ep_out(&m, 0x00B1, 0xF8, 0);
    rl_ep_out(&m, 0x00B2, 0xFC, 0);
    CHECK_EQ(rl_ep_mem_wait(&m, 0x0000, 10, false), 1u);
    CHECK_EQ(rl_ep_mem_wait(&m, 0x4000, 10, true), 1u);
    rl_ep_out(&m, 0x00BF, 0x04, 0);
    CHECK_EQ(rl_ep_mem_wait(&m, 0x0000, 10, false), 0u);
    CHECK_EQ(rl_ep_mem_wait(&m, 0x0000, 10, true), 1u);
    rl_ep_out(&m, 0x00BF, 0x08, 0);
    CHECK_EQ(rl_ep_mem_wait(&m, 0x0000, 10, true), 0u);
    rl_ep_out(&m, 0x00BF, 0x0C, 0);
    CHECK_EQ(rl_ep_mem_wait(&m, 0x4000, 10, true), 0u);
    CHECK_EQ(rl_ep_slot_start(&m, 0), 0u);
    CHECK_EQ(rl_ep_next_slot(&m, 0), 5u);
    CHECK_EQ(rl_ep_next_slot(&m, 5), 9u);
    CHECK_EQ(rl_ep_mem_wait(&m, 0x8000, 0, false), 0u);
    CHECK_EQ(rl_ep_mem_wait(&m, 0x8000, 1, false), 4u);
    CHECK_EQ(rl_ep_mem_wait(&m, 0x8000, 5, false), 0u);
    CHECK_EQ(rl_ep_mem_wait(&m, 0x8000, 6, false), 3u);
    CHECK_EQ(rl_ep_mem_wait(&m, 0x8000, 256, false), 0u);
    CHECK_EQ(rl_ep_mem_wait(&m, 0x8000, 257, false), 4u);
    unsigned total = 0;
    for (uint64_t t = 0; t < RL_NICK_LINE_T; t = rl_ep_next_slot(&m, t))
        total++;
    CHECK_EQ(total, RL_NICK_SLOTS);
    CHECK_EQ(rl_ep_mem_wait(&m, 0x4000, 1, false), 0u);
    rl_ep_out(&m, 0x00BF, 0x0D, 0);
    CHECK_EQ(rl_ep_mem_wait(&m, 0x4000, 1, false), 4u);
    CHECK_EQ(rl_ep_mem_wait(&m, 0x0000, 1, false), 0u);
    rl_ep_free(&m);
}

TEST(keyboard_rows)
{
    rl_ep m;
    CHECK(rl_ep_init(&m, RL_EP_128, NULL, 0, 0));
    for (unsigned r = 0; r < 10; r++) {
        rl_ep_out(&m, 0x00B5, (uint8_t)r, 1);
        CHECK_EQ(rl_ep_in(&m, 0x00B5, 1), 0xFF);
    }
    rl_ep_key(&m, RL_EP_KEY_A, true);
    rl_ep_key(&m, RL_EP_KEY_ENTER, true);
    rl_ep_key(&m, RL_EP_KEY_LBRACKET, true);
    rl_ep_out(&m, 0x00B5, 1, 2);
    CHECK_EQ(rl_ep_in(&m, 0x00B5, 2), 0xBF);
    rl_ep_out(&m, 0x00B5, 7, 2);
    CHECK_EQ(rl_ep_in(&m, 0x00B5, 2), 0xBF);
    rl_ep_out(&m, 0x00B5, 9, 2);
    CHECK_EQ(rl_ep_in(&m, 0x00B5, 2), 0xDF);
    rl_ep_out(&m, 0x00B5, 10, 2);
    CHECK_EQ(rl_ep_in(&m, 0x00B5, 2), 0xFF);
    rl_ep_key(&m, RL_EP_KEY_A, false);
    rl_ep_out(&m, 0x00B5, 1, 3);
    CHECK_EQ(rl_ep_in(&m, 0x00B5, 3), 0xFF);
    rl_ep_free(&m);
}

TEST(joysticks)
{
    rl_ep m;
    CHECK(rl_ep_init(&m, RL_EP_128, NULL, 0, 0));
    rl_ep_joystick(&m, 0, RL_EP_JOY_UP | RL_EP_JOY_LEFT | RL_EP_JOY_FIRE);
    rl_ep_out(&m, 0x00B5, 7, 1);
    CHECK_EQ(rl_ep_in(&m, 0x00B5, 1), (uint8_t)~0x28u);
    rl_ep_out(&m, 0x00B5, 8, 1);
    CHECK_EQ(rl_ep_in(&m, 0x00B5, 1), (uint8_t)~0x40u);
    rl_ep_joystick(&m, 1, RL_EP_JOY_FIRE | RL_EP_JOY_RIGHT);
    rl_ep_joystick(&m, 2, RL_EP_JOY_DOWN);
    static const uint8_t want[5] = {0x06, 0x07, 0x05, 0x07, 0x06};
    for (unsigned r = 0; r < 5; r++) {
        rl_ep_out(&m, 0x00B5, (uint8_t)r, 2);
        CHECK_EQ(rl_ep_in(&m, 0x00B6, 2) & 0x07, want[r]);
    }
    rl_ep_free(&m);
}

static uint8_t printed[4];
static unsigned n_printed;

static void on_print(void *user, uint64_t cycle, uint8_t byte)
{
    (void)user;
    (void)cycle;
    if (n_printed < 4)
        printed[n_printed++] = byte;
}

TEST(cassette_printer_serial_bits)
{
    rl_ep m;
    CHECK(rl_ep_init(&m, RL_EP_128, NULL, 0, 0));
    CHECK_EQ(rl_ep_in(&m, 0x00B6, 1) & 0xF8, 0x00);
    rl_ep_tape_in(&m, false, 2);
    CHECK_EQ(rl_ep_in(&m, 0x00B6, 2) & 0xC0, 0xC0);
    rl_ep_tape_in(&m, true, 3);
    CHECK_EQ(rl_ep_in(&m, 0x00B6, 3) & 0xC0, 0x00);
    rl_ep_out(&m, 0x00B5, 0x40, 4);
    CHECK(rl_ep_tape_motor(&m, 0));
    CHECK(!rl_ep_tape_motor(&m, 1));
    rl_ep_out(&m, 0x00B5, 0x80, 4);
    CHECK(!rl_ep_tape_motor(&m, 0));
    CHECK(rl_ep_tape_motor(&m, 1));
    CHECK(!rl_ep_tape_out(&m, 5));
    rl_ep_out(&m, 0x00A8, 0x20, 5);
    rl_ep_out(&m, 0x00A7, 0x08, 5);
    CHECK(rl_ep_tape_out(&m, 6));
    rl_ep_printer_busy(&m, true);
    CHECK_EQ(rl_ep_in(&m, 0x00B6, 7) & 0x08, 0x08);
    rl_ep_set_printer(&m, on_print, NULL);
    n_printed = 0;
    rl_ep_out(&m, 0x00B6, 'E', 8);
    rl_ep_out(&m, 0x00B5, 0x10, 9);
    rl_ep_out(&m, 0x00B5, 0x10, 10);
    rl_ep_out(&m, 0x00B6, 'P', 11);
    rl_ep_out(&m, 0x00B5, 0x00, 12);
    rl_ep_out(&m, 0x00B5, 0x10, 13);
    CHECK_EQ(n_printed, 2u);
    CHECK_EQ(printed[0], 'E');
    CHECK_EQ(printed[1], 'P');
    rl_ep_serial_in(&m, false, true, 14);
    CHECK_EQ(rl_ep_in(&m, 0x00B6, 14) & 0x30, 0x20);
    rl_ep_out(&m, 0x00B7, 0x03, 15);
    CHECK_EQ(m.b7, 0x03);
    rl_ep_free(&m);
}
