/**
 * @file pokey_test.c
 * @brief POKEY timers, noise generator, keyboard and pot scans, serial
 * output and IRQ timing against the hardware manual's measured cycles.
 */
#include "pokey.h"
#include "runner.h"

static rl_pokey dev;

static bool irq_seen(uint64_t cycle, uint8_t bit) { return (rl_pokey_read(&dev, cycle, RL_POKEY_IRQST) & bit) == 0; }

static uint64_t first_irq(uint64_t from, uint64_t to, uint8_t bit)
{
    for (uint64_t c = from; c < to; c++)
        if (irq_seen(c, bit))
            return c;
    return 0;
}

TEST(random_after_init_exit_in_9_bit_mode_reads_1f)
{
    rl_pokey_reset(&dev, NULL);
    rl_pokey_write(&dev, 0, RL_POKEY_SKCTL, 0);
    rl_pokey_write(&dev, 10, RL_POKEY_AUDCTL, 0x80);
    CHECK_EQ(rl_pokey_read(&dev, 40, RL_POKEY_RANDOM), 0xFF);
    rl_pokey_write(&dev, 100, RL_POKEY_SKCTL, 3);
    CHECK_EQ(rl_pokey_read(&dev, 104, RL_POKEY_RANDOM), 0x1F);
}

TEST(random_once_per_line_in_9_bit_mode_shows_the_manual_sequence)
{
    rl_pokey_reset(&dev, NULL);
    rl_pokey_write(&dev, 0, RL_POKEY_AUDCTL, 0x80);
    rl_pokey_write(&dev, 1, RL_POKEY_SKCTL, 3);
    static const uint8_t want[5] = {0x00, 0xDF, 0xEE, 0x16, 0xB9};
    uint8_t got[512 + 5];
    for (unsigned i = 0; i < 512 + 5; i++)
        got[i] = rl_pokey_read(&dev, 2 + 114ull * i, RL_POKEY_RANDOM);
    bool found = false;
    for (unsigned i = 0; i < 512 && !found; i++)
        found = got[i] == want[0] && got[i + 1] == want[1] && got[i + 2] == want[2] && got[i + 3] == want[3] &&
                got[i + 4] == want[4];
    CHECK(found);
}

TEST(fast_timer_1_period_0_fires_8_then_every_4_cycles_after_stimer)
{
    rl_pokey_reset(&dev, NULL);
    rl_pokey_write(&dev, 0, RL_POKEY_AUDCTL, 0x40);
    rl_pokey_write(&dev, 1, RL_POKEY_AUDF1, 0);
    rl_pokey_write(&dev, 100, RL_POKEY_STIMER, 0);
    rl_pokey_write(&dev, 101, RL_POKEY_IRQEN, RL_POKEY_IRQ_TIMER1);
    CHECK_EQ(first_irq(100, 200, RL_POKEY_IRQ_TIMER1), 108u);
    rl_pokey_write(&dev, 108, RL_POKEY_IRQEN, 0);
    rl_pokey_write(&dev, 109, RL_POKEY_IRQEN, RL_POKEY_IRQ_TIMER1);
    CHECK_EQ(first_irq(110, 200, RL_POKEY_IRQ_TIMER1), 112u);
}

TEST(fast_timer_period_is_audf_plus_4)
{
    rl_pokey_reset(&dev, NULL);
    rl_pokey_write(&dev, 0, RL_POKEY_AUDCTL, 0x40);
    rl_pokey_write(&dev, 1, RL_POKEY_AUDF1, 5);
    rl_pokey_write(&dev, 100, RL_POKEY_STIMER, 0);
    rl_pokey_write(&dev, 101, RL_POKEY_IRQEN, RL_POKEY_IRQ_TIMER1);
    CHECK_EQ(first_irq(100, 200, RL_POKEY_IRQ_TIMER1), 113u);
    rl_pokey_write(&dev, 113, RL_POKEY_IRQEN, 0);
    rl_pokey_write(&dev, 114, RL_POKEY_IRQEN, RL_POKEY_IRQ_TIMER1);
    CHECK_EQ(first_irq(115, 200, RL_POKEY_IRQ_TIMER1), 122u);
}

TEST(linked_fast_timers_period_is_n_plus_7)
{
    rl_pokey_reset(&dev, NULL);
    rl_pokey_write(&dev, 0, RL_POKEY_AUDCTL, 0x50);
    rl_pokey_write(&dev, 1, RL_POKEY_AUDF1, 0);
    rl_pokey_write(&dev, 2, RL_POKEY_AUDF2, 0);
    rl_pokey_write(&dev, 100, RL_POKEY_STIMER, 0);
    rl_pokey_write(&dev, 101, RL_POKEY_IRQEN, RL_POKEY_IRQ_TIMER2);
    uint64_t a = first_irq(100, 300, RL_POKEY_IRQ_TIMER2);
    CHECK_EQ(a, 110u);
    rl_pokey_write(&dev, a, RL_POKEY_IRQEN, 0);
    rl_pokey_write(&dev, a + 1, RL_POKEY_IRQEN, RL_POKEY_IRQ_TIMER2);
    CHECK_EQ(first_irq(a + 2, 300, RL_POKEY_IRQ_TIMER2), a + 7);
}

TEST(linked_fast_16_bit_period)
{
    rl_pokey_reset(&dev, NULL);
    rl_pokey_write(&dev, 0, RL_POKEY_AUDCTL, 0x50);
    rl_pokey_write(&dev, 1, RL_POKEY_AUDF1, 0x40);
    rl_pokey_write(&dev, 2, RL_POKEY_AUDF2, 0x01);
    rl_pokey_write(&dev, 100, RL_POKEY_STIMER, 0);
    rl_pokey_write(&dev, 101, RL_POKEY_IRQEN, RL_POKEY_IRQ_TIMER2);
    uint64_t a = first_irq(100, 2000, RL_POKEY_IRQ_TIMER2);
    rl_pokey_write(&dev, a, RL_POKEY_IRQEN, 0);
    rl_pokey_write(&dev, a + 1, RL_POKEY_IRQEN, RL_POKEY_IRQ_TIMER2);
    CHECK_EQ(first_irq(a + 2, 2000, RL_POKEY_IRQ_TIMER2), a + 0x140 + 7);
}

TEST(slow_clocks_fire_83_and_24_cycles_after_init_exit)
{
    rl_pokey_reset(&dev, NULL);
    rl_pokey_write(&dev, 0, RL_POKEY_SKCTL, 0);
    rl_pokey_write(&dev, 1, RL_POKEY_AUDCTL, 0x01);
    rl_pokey_write(&dev, 2, RL_POKEY_AUDF1, 0);
    rl_pokey_write(&dev, 3, RL_POKEY_IRQEN, RL_POKEY_IRQ_TIMER1);
    rl_pokey_write(&dev, 1000, RL_POKEY_SKCTL, 3);
    CHECK_EQ(first_irq(1000, 2000, RL_POKEY_IRQ_TIMER1), 1083u);
    rl_pokey_write(&dev, 3000, RL_POKEY_SKCTL, 0);
    rl_pokey_write(&dev, 3001, RL_POKEY_AUDCTL, 0x00);
    rl_pokey_write(&dev, 3002, RL_POKEY_IRQEN, 0);
    rl_pokey_write(&dev, 3003, RL_POKEY_IRQEN, RL_POKEY_IRQ_TIMER1);
    rl_pokey_write(&dev, 4000, RL_POKEY_SKCTL, 3);
    CHECK_EQ(first_irq(4000, 5000, RL_POKEY_IRQ_TIMER1), 4024u);
}

TEST(slow_timer_period_is_n_plus_1_ticks)
{
    rl_pokey_reset(&dev, NULL);
    rl_pokey_write(&dev, 0, RL_POKEY_SKCTL, 3);
    rl_pokey_write(&dev, 1, RL_POKEY_AUDF1, 9);
    rl_pokey_write(&dev, 2, RL_POKEY_IRQEN, RL_POKEY_IRQ_TIMER1);
    uint64_t a = first_irq(3, 2000, RL_POKEY_IRQ_TIMER1);
    CHECK(a > 0);
    rl_pokey_write(&dev, a, RL_POKEY_IRQEN, 0);
    rl_pokey_write(&dev, a + 1, RL_POKEY_IRQEN, RL_POKEY_IRQ_TIMER1);
    CHECK_EQ(first_irq(a + 2, 2000, RL_POKEY_IRQ_TIMER1), a + 280);
}

TEST(next_irq_predicts_the_first_readable_cycle)
{
    rl_pokey_reset(&dev, NULL);
    rl_pokey_write(&dev, 0, RL_POKEY_AUDCTL, 0x40);
    rl_pokey_write(&dev, 1, RL_POKEY_AUDF1, 5);
    rl_pokey_write(&dev, 100, RL_POKEY_STIMER, 0);
    rl_pokey_write(&dev, 101, RL_POKEY_IRQEN, RL_POKEY_IRQ_TIMER1);
    CHECK_EQ(rl_pokey_next_irq(&dev, 102), 113u);
    CHECK(!irq_seen(112, RL_POKEY_IRQ_TIMER1));
    CHECK(irq_seen(113, RL_POKEY_IRQ_TIMER1));
    rl_pokey_write(&dev, 200, RL_POKEY_IRQEN, 0);
    CHECK_EQ(rl_pokey_next_irq(&dev, 201), UINT64_MAX);
}

static uint8_t held_key = 0xFF;
static bool held_shift;

static bool key(void *user, uint8_t code, bool *kr2, uint64_t cycle)
{
    (void)user;
    (void)cycle;
    *kr2 = code == 0x10 && held_shift;
    return code == held_key;
}

TEST(keyboard_scan_latches_a_held_key_with_shift)
{
    rl_pokey_bus bus = {.key = key};
    rl_pokey_reset(&dev, &bus);
    held_key = 0x15;
    held_shift = true;
    rl_pokey_write(&dev, 0, RL_POKEY_IRQEN, RL_POKEY_IRQ_KEY);
    rl_pokey_write(&dev, 1, RL_POKEY_SKCTL, 3);
    uint64_t end = 1 + 114ull * 64 * 3;
    CHECK(irq_seen(end, RL_POKEY_IRQ_KEY));
    CHECK_EQ(rl_pokey_read(&dev, end, RL_POKEY_KBCODE), 0x55);
    CHECK_EQ(rl_pokey_read(&dev, end, RL_POKEY_SKSTAT) & 0x0C, 0);
    held_key = 0xFF;
    held_shift = false;
    end += 114ull * 64 * 3;
    CHECK_EQ(rl_pokey_read(&dev, end, RL_POKEY_SKSTAT) & 0x0C, 0x0C);
    CHECK_EQ(rl_pokey_read(&dev, end, RL_POKEY_KBCODE), 0x55);
}

static uint8_t pot(void *user, unsigned index, uint64_t cycle)
{
    (void)user;
    (void)cycle;
    return (uint8_t)(index == 0 ? 100 : RL_POKEY_POT_OPEN);
}

TEST(pot_scan_counts_lines_until_each_input_trips)
{
    rl_pokey_bus bus = {.pot = pot};
    rl_pokey_reset(&dev, &bus);
    rl_pokey_write(&dev, 0, RL_POKEY_SKCTL, 3);
    rl_pokey_write(&dev, 10, RL_POKEY_POTGO, 0);
    CHECK_EQ(rl_pokey_read(&dev, 11, RL_POKEY_ALLPOT), 0xFF);
    uint64_t end = 10 + 114ull * 230;
    CHECK_EQ(rl_pokey_read(&dev, end, RL_POKEY_POT0), 100);
    CHECK_EQ(rl_pokey_read(&dev, end, RL_POKEY_POT0 + 1), 228);
    CHECK_EQ(rl_pokey_read(&dev, end, RL_POKEY_ALLPOT), 0);
}

static uint8_t sent[4];
static unsigned nsent;

static void serial(void *user, uint8_t byte, uint64_t done)
{
    (void)user;
    (void)done;
    if (nsent < 4)
        sent[nsent++] = byte;
}

TEST(serial_output_sends_queued_bytes_and_raises_ready_and_complete)
{
    rl_pokey_bus bus = {.serial = serial};
    rl_pokey_reset(&dev, &bus);
    nsent = 0;
    rl_pokey_write(&dev, 0, RL_POKEY_AUDCTL, 0x28);
    rl_pokey_write(&dev, 1, RL_POKEY_AUDF3, 0x28);
    rl_pokey_write(&dev, 2, RL_POKEY_AUDF4, 0x00);
    rl_pokey_write(&dev, 3, RL_POKEY_SKCTL, 0x23);
    rl_pokey_write(&dev, 4, RL_POKEY_IRQEN, RL_POKEY_IRQ_SEROR);
    rl_pokey_write(&dev, 5, RL_POKEY_STIMER, 0);
    CHECK(irq_seen(6, RL_POKEY_IRQ_SEROC));
    rl_pokey_write(&dev, 10, RL_POKEY_SEROUT, 0x31);
    uint64_t a = first_irq(11, 2000, RL_POKEY_IRQ_SEROR);
    CHECK(a > 0);
    CHECK(!irq_seen(a, RL_POKEY_IRQ_SEROC));
    rl_pokey_write(&dev, a + 1, RL_POKEY_SEROUT, 0x52);
    rl_pokey_catch_up(&dev, a + 20 * 2 * 48 * 2);
    CHECK_EQ(nsent, 2u);
    CHECK_EQ(sent[0], 0x31);
    CHECK_EQ(sent[1], 0x52);
    CHECK(irq_seen(dev.s.cycle, RL_POKEY_IRQ_SEROC));
}

TEST(serial_input_sets_serin_and_overrun)
{
    rl_pokey_reset(&dev, NULL);
    rl_pokey_write(&dev, 0, RL_POKEY_IRQEN, RL_POKEY_IRQ_SERIR);
    rl_pokey_receive(&dev, 10, 0x41);
    CHECK_EQ(rl_pokey_read(&dev, 11, RL_POKEY_SERIN), 0x41);
    CHECK(irq_seen(11, RL_POKEY_IRQ_SERIR));
    CHECK_EQ(rl_pokey_read(&dev, 11, RL_POKEY_SKSTAT) & 0x20, 0x20);
    rl_pokey_receive(&dev, 20, 0x42);
    CHECK_EQ(rl_pokey_read(&dev, 21, RL_POKEY_SKSTAT) & 0x20, 0);
    rl_pokey_write(&dev, 22, RL_POKEY_SKRES, 0);
    CHECK_EQ(rl_pokey_read(&dev, 23, RL_POKEY_SKSTAT) & 0x20, 0x20);
}

TEST(pure_tone_makes_a_square_wave_and_volume_only_a_level)
{
    rl_pokey_reset(&dev, NULL);
    rl_pokey_write(&dev, 0, RL_POKEY_SKCTL, 3);
    rl_pokey_write(&dev, 1, RL_POKEY_AUDF3, 20);
    rl_pokey_write(&dev, 2, RL_POKEY_AUDC3, 0xAF);
    rl_pokey_catch_up(&dev, 28 * 4000);
    uint16_t s[4096];
    size_t n = rl_pokey_drain(&dev, s, 4096);
    CHECK(n == 4000);
    uint16_t lo = 65535, hi = 0;
    for (size_t i = 100; i < n; i++) {
        if (s[i] < lo)
            lo = s[i];
        if (s[i] > hi)
            hi = s[i];
    }
    CHECK_EQ(lo, 0);
    CHECK_EQ(hi, 15u * 65535u / 75u);
    rl_pokey_write(&dev, 28 * 4000, RL_POKEY_AUDC3, 0x18);
    rl_pokey_catch_up(&dev, 28 * 4100);
    n = rl_pokey_drain(&dev, s, 4096);
    CHECK_EQ(s[n - 1], 8u * 65535u / 75u);
}
