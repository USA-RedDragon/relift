/**
 * @file tape_test.c
 * @brief CAS images played into the cassette input: the sample layout of
 * a 500 and a 1500 baud tape, a Model I polling port FF for the 500 baud
 * clock and data pulses, and a Model III taking the 1500 baud rise and
 * fall interrupts through ports E0 and FF.
 */
#include <string.h>

#include "cassette.h"
#include "runner.h"
#include "trs80.h"

TEST(tape_layout_follows_the_cas_cycles)
{
    static const uint8_t low[] = {0x00, 0xA5, 0x80};
    rl_trs80_tape t;
    rl_trs80_tape_init(&t, low, sizeof low, false);
    CHECK_EQ(t.speed, RL_TRS80_CAS_500);
    CHECK_EQ(t.rate, 44100u);
    CHECK_EQ(rl_trs80_tape_samples(&t), (3u * 16u + 1u + 2u) * 44u);
    CHECK_EQ(rl_trs80_tape_level(&t, 0), 0);
    CHECK_EQ(rl_trs80_tape_level(&t, 32), 1);
    CHECK_EQ(rl_trs80_tape_level(&t, 38), -1);
    CHECK_EQ(rl_trs80_tape_level(&t, 44 + 32), 0);
    CHECK_EQ(rl_trs80_tape_next_change(&t, 0), 32u);
    CHECK_EQ(rl_trs80_tape_next_change(&t, 32), 38u);
    CHECK_EQ(rl_trs80_tape_next_change(&t, 38), 44u);
    CHECK_EQ(rl_trs80_tape_next_change(&t, 44), 88u + 32u);
    uint64_t data = 33u * 44u;
    CHECK_EQ(rl_trs80_tape_level(&t, data + 32), 1);
    CHECK_EQ(rl_trs80_tape_level(&t, data + 44 + 32), 1);
    CHECK_EQ(rl_trs80_tape_level(&t, data + 3 * 44 + 32), 0);
    CHECK_EQ(rl_trs80_tape_level(&t, 0), 0);

    static const uint8_t high[] = {0x55, 0x7F, 0x80};
    rl_trs80_tape_init(&t, high, sizeof high, false);
    CHECK_EQ(t.speed, RL_TRS80_CAS_1500);
    CHECK_EQ(rl_trs80_tape_samples(&t), 4u * 32u + 4u * 16u + 32u + 7u * 16u + 44u + 16u + 7u * 32u + 88u);
    CHECK_EQ(rl_trs80_tape_level(&t, 0), 1);
    CHECK_EQ(rl_trs80_tape_level(&t, 16), -1);
    CHECK_EQ(rl_trs80_tape_next_change(&t, 0), 16u);
    CHECK_EQ(rl_trs80_tape_next_change(&t, 16), 32u);
    CHECK_EQ(rl_trs80_tape_level(&t, 32), 1);
    CHECK_EQ(rl_trs80_tape_next_change(&t, 32), 40u);

    rl_trs80_tape_init(&t, low, sizeof low, true);
    CHECK_EQ(t.speed, RL_TRS80_CAS_250);
    CHECK_EQ(t.rate, 22050u);
}

static unsigned decode_500(const uint64_t *pulses, unsigned n, unsigned first, uint64_t half, uint8_t *out,
                           unsigned max)
{
    unsigned bytes = 0, bits = 0;
    uint8_t cur = 0;
    for (unsigned i = first; i < n && bytes < max;) {
        bool one = i + 1 < n && pulses[i + 1] - pulses[i] < half;
        cur = (uint8_t)(cur << 1 | (one ? 1u : 0u));
        i += one ? 2 : 1;
        if (++bits == 8) {
            out[bytes++] = cur;
            bits = 0;
            cur = 0;
        }
    }
    return bytes;
}

TEST(model1_reads_500_baud_pulses_on_port_ff)
{
    static const uint8_t tape[] = {0xA5, 0x3C, 0xD2};
    rl_trs80 m;
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL1, NULL, 0, NULL, 0, 0x4000));
    rl_trs80_insert_tape(&m, tape, sizeof tape, false, 0);
    rl_trs80_out(&m, 0xFF, 0x04, 100);
    static uint64_t pulses[256];
    unsigned n = 0;
    uint64_t end = rl_trs80_cycle_at(&m, rl_trs80_ns(&m, 100) + 60000000ull);
    for (uint64_t t = 100; t < end && n < 256; t += 20) {
        if (rl_trs80_in(&m, 0xFF, t) & 0x80) {
            pulses[n++] = t;
            rl_trs80_out(&m, 0xFF, 0x04, t);
        }
    }
    CHECK_EQ(n, 3u * 8u + 4u + 4u + 4u);
    uint64_t cycle = rl_trs80_cycle_at(&m, rl_trs80_ns(&m, 100) + 44u * 1000000000ull / 44100u) - 100u;
    CHECK(pulses[1] - pulses[0] > cycle - 30 && pulses[1] - pulses[0] < cycle + 30);
    uint8_t got[3];
    CHECK_EQ(decode_500(pulses, n, 0, cycle * 3 / 2, got, 3), 3u);
    CHECK_EQ(got[0], 0xA5);
    CHECK_EQ(got[1], 0x3C);
    CHECK_EQ(got[2], 0xD2);
    rl_trs80_free(&m);
}

TEST(model3_takes_1500_baud_edges_as_interrupts)
{
    static const uint8_t tape[] = {0x55, 0x7F, 0xC3, 0x0A};
    rl_trs80 m;
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL3, NULL, 0, NULL, 0, 0xC000));
    rl_trs80_insert_tape(&m, tape, sizeof tape, false, 0);
    rl_trs80_out(&m, 0xE0, RL_TRS80_IRQ_CASS_RISE | RL_TRS80_IRQ_CASS_FALL, 10);
    rl_trs80_out(&m, 0xEC, 0x02, 20);
    static uint64_t when[256];
    static uint8_t kind[256];
    static uint8_t level[256];
    unsigned n = 0;
    uint64_t t = 20, end = rl_trs80_cycle_at(&m, 30000000ull);
    while (t < end && n < 256) {
        t = rl_trs80_next_event(&m, t);
        if (!(rl_trs80_pending(&m, t) & RL_TRS80_PEND_INT))
            continue;
        uint8_t e0 = (uint8_t)~rl_trs80_in(&m, 0xE0, t);
        uint8_t ff = rl_trs80_in(&m, 0xFF, t);
        CHECK_EQ(ff & 0x02, 0x02);
        when[n] = t;
        kind[n] = e0 & 3u;
        level[n] = ff & 1u;
        n++;
        CHECK_EQ(rl_trs80_pending(&m, t), 0);
    }
    unsigned bits = 0;
    uint8_t bytes[4] = {0};
    for (unsigned i = 0; i + 1 < n; i++) {
        if (kind[i] != RL_TRS80_IRQ_CASS_FALL || kind[i + 1] != RL_TRS80_IRQ_CASS_RISE)
            continue;
        CHECK_EQ(level[i], 0);
        CHECK_EQ(level[i + 1], 1);
        bool one = when[i + 1] - when[i] < 550;
        if (bits < 32)
            bytes[bits / 8] = (uint8_t)(bytes[bits / 8] << 1 | (one ? 1u : 0u));
        bits++;
    }
    CHECK_EQ(bits, 32u);
    CHECK_EQ(bytes[0], 0x55);
    CHECK_EQ(bytes[1], 0x7F);
    CHECK_EQ(bytes[2], 0xC3);
    CHECK_EQ(bytes[3], 0x0A);
    rl_trs80_free(&m);
}
