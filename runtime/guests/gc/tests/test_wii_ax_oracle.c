/** @file test_wii_ax_oracle.c
 * @brief Own impulse controls repeated against DSP-LLE with replacement ROMs.
 * These vectors establish bypass/linear behavior, not console polyphase taps.
 */
#include "runner.h"
#include "gc_int.h"

static void word(rl_gc *m, uint32_t address, uint16_t value)
{
    uint8_t *p = rl_gc_ram(m, address, 2);
    CHECK(p != NULL);
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)value;
}

static uint16_t read_word(rl_gc *m, uint32_t address)
{
    const uint8_t *p = rl_gc_ram(m, address, 2);
    return p ? (uint16_t)((uint16_t)p[0] << 8 | p[1]) : UINT16_MAX;
}

TEST(wii_ax_oracle_bypass_and_linear_signed_impulses)
{
    static const struct { unsigned at; int16_t value; } input[] = {
        {0, 12288}, {16, 8192}, {32, 4096}, {48, -8192},
        {64, -12288}, {80, -4096}, {95, 8193},
    };
    static const struct { unsigned at; int16_t value; } linear[] = {
        {2, 12288}, {15, 6144}, {27, 1024}, {28, 2048}, {40, -4096},
        {41, -2048}, {53, -9216}, {66, -4096}, {78, 8193},
    };
    const uint32_t pb = 0x10000100, source = 0x4000, out = 0x10001000;
    const uint32_t dsp = 0xcc005000;
    const uint16_t command[] = {
        0, 0, 0x5000, 4, 0x1000, 0x0100,
        11, 0x8000, 0, 0x6000, 0x1000, 0x1000, 14,
    };
    for (unsigned mode = 0; mode < 2; mode++) {
        rl_gc *m = rl_gc_create_model(RL_GC_WII);
        CHECK(m != NULL);
        m->dsp_hash = 0x4cc52064;
        word(m, pb + 4 * 2, mode ? 1 : 2);
        word(m, pb + 7 * 2, 3);
        word(m, pb + 8 * 2, 1);
        word(m, pb + 10 * 2, 0x8000);
        word(m, pb + 12 * 2, 0x8000);
        word(m, pb + 53 * 2, 0x8000);
        word(m, pb + 56 * 2, 10);
        word(m, pb + 58 * 2, (uint16_t)(source / 2));
        word(m, pb + 60 * 2, (uint16_t)(source / 2 + 255));
        word(m, pb + 62 * 2, (uint16_t)(source / 2));
        word(m, pb + 79 * 2, 0x0800);
        if (mode) {
            word(m, pb + 83 * 2, 1);
            word(m, pb + 84 * 2, 0x4000);
            word(m, pb + 85 * 2, 0x4000);
        }
        for (unsigned i = 0; i < sizeof input / sizeof *input; i++)
            word(m, source + input[i].at * 2, (uint16_t)input[i].value);
        for (unsigned i = 0; i < sizeof command / sizeof *command; i++)
            word(m, 0x10000400 + i * 2, command[i]);
        rl_gc_write(m, dsp, 4, 0xbabe0000u | (sizeof command / sizeof *command));
        rl_gc_write(m, dsp, 4, 0x10000400);
        CHECK_EQ(rl_gc_read(m, dsp + 4, 4), 0xdcd10004);
        CHECK_EQ(rl_gc_read(m, dsp + 4, 4), 0xdcd10002);
        rl_gc_write(m, dsp, 4, 0xcdd10000);
        CHECK_EQ(rl_gc_read(m, dsp + 4, 4), 0xdcd10001);
        uint16_t expected[96] = {0};
        if (mode) {
            for (unsigned i = 0; i < sizeof linear / sizeof *linear; i++)
                expected[linear[i].at] = (uint16_t)linear[i].value;
        } else {
            for (unsigned i = 0; i < sizeof input / sizeof *input; i++)
                expected[input[i].at] = (uint16_t)input[i].value;
        }
        for (unsigned i = 0; i < 96; i++) {
            CHECK_EQ(read_word(m, out + i * 4), expected[i]);
            CHECK_EQ(read_word(m, out + i * 4 + 2), expected[i]);
        }
        CHECK_EQ(read_word(m, pb + 62 * 2), source / 2 + (mode ? 120 : 96));
        CHECK_EQ(read_word(m, pb + 85 * 2), mode ? 0x4000 : 0);
        CHECK_EQ(read_word(m, pb + 8 * 2), 1);
        rl_gc_destroy(m);
    }
}
