/**
 * @file audio_test.c
 * @brief The Pokémon Mini sound device on synthetic register sequences: the
 * register masks, every volume level, the mute bits, timer 3's comparator
 * in 16- and 8-bit modes, PokeMini's rules, and the rendered stream against
 * a clock-by-clock box filter of the level.
 */
#include "pokemini.h"
#include "runner.h"

#include <string.h>

static pokemini m, ref;
static uint8_t mem[POKEMINI_MEM_SIZE], ref_mem[POKEMINI_MEM_SIZE];

static void tone(pokemini *p, uint8_t scale, uint8_t mode, unsigned preset, unsigned pivot, uint8_t vol)
{
    pokemini_io_write(p, 0x19, 0x30, 0);
    pokemini_io_write(p, 0x1C, scale, 0);
    pokemini_io_write(p, 0x4A, (uint8_t)preset, 0);
    pokemini_io_write(p, 0x4B, (uint8_t)(preset >> 8), 0);
    pokemini_io_write(p, 0x4C, (uint8_t)pivot, 0);
    pokemini_io_write(p, 0x4D, (uint8_t)(pivot >> 8), 0);
    pokemini_io_write(p, 0x48, mode, 0);
    if (!(mode & 0x80u))
        pokemini_io_write(p, 0x49, 0x06, 0);
    pokemini_io_write(p, 0x71, vol, 0);
}

static void boot(pokemini *p, uint8_t *window)
{
    CHECK_EQ(pokemini_init(p, window, NULL, 0), 0);
}

TEST(audio_registers_power_on_and_masks)
{
    boot(&m, mem);
    CHECK_EQ(pokemini_io_class(0x70), POKEMINI_IO_AUDIO);
    CHECK_EQ(pokemini_io_class(0x71), POKEMINI_IO_AUDIO);
    CHECK_EQ(pokemini_io_read(&m, 0x70, 1), 0);
    CHECK_EQ(pokemini_io_read(&m, 0x71, 1), 0);
    pokemini_io_write(&m, 0x70, 0xFF, 2);
    pokemini_io_write(&m, 0x71, 0xFC, 2);
    CHECK_EQ(pokemini_io_read(&m, 0x70, 3), 0x07);
    CHECK_EQ(pokemini_io_read(&m, 0x71, 3), 0x04);
    CHECK_EQ(pokemini_io_peek(&m, 0x71), 0x04);
    CHECK_EQ(m.unhandled[0x70], 0u);
    CHECK_EQ(m.unhandled[0x71], 0u);
}

TEST(audio_levels_and_mute)
{
    static const uint32_t want[4] = {PM_AUDIO_SILENCE, PM_AUDIO_HALF, PM_AUDIO_HALF, PM_AUDIO_FULL};
    boot(&m, mem);
    tone(&m, 0x08, 0x86, 99, 200, 3);
    pokemini_catch_up(&m, 10);
    CHECK(pm_audio_drive(&m.audio));
    for (unsigned v = 0; v < 8u; v++) {
        pokemini_io_write(&m, 0x71, (uint8_t)v, 20);
        CHECK_EQ(m.audio.level, want[v & 3u]);
        for (unsigned c = 1; c < 4u; c++) {
            pokemini_io_write(&m, 0x70, (uint8_t)c, 20);
            CHECK_EQ(m.audio.level, PM_AUDIO_SILENCE);
        }
        pokemini_io_write(&m, 0x70, 0x04, 20);
        CHECK_EQ(m.audio.level, want[v & 3u]);
        pokemini_io_write(&m, 0x70, 0x00, 20);
    }
}

TEST(audio_drive_follows_the_pivot_in_16_bit_mode)
{
    boot(&m, mem);
    tone(&m, 0x08, 0x86, 99, 49, 3);
    unsigned high = 0, edges = 0;
    int last = pm_audio_drive(&m.audio);
    for (uint64_t c = 1; c <= 2000u; c++) {
        pokemini_catch_up(&m, c);
        int d = pm_audio_drive(&m.audio);
        CHECK_EQ(m.audio.level, d ? PM_AUDIO_FULL : PM_AUDIO_SILENCE);
        high += (unsigned)d;
        edges += d != last;
        last = d;
    }
    CHECK_EQ(high, 1000u);
    CHECK_EQ(edges, 20u);
    pokemini_io_write(&m, 0x48, 0x82, 2001);
    pokemini_catch_up(&m, 2001);
    CHECK(!pm_audio_drive(&m.audio));
    pokemini_catch_up(&m, 4001);
    CHECK(!pm_audio_drive(&m.audio));
}

TEST(audio_drive_uses_the_high_byte_in_8_bit_mode)
{
    boot(&m, mem);
    tone(&m, 0x80, 0x00, 0x0000, 0x0000, 3);
    pokemini_io_write(&m, 0x4B, 0x09, 0);
    pokemini_io_write(&m, 0x4C, 0xFF, 0);
    pokemini_io_write(&m, 0x4D, 0x04, 0);
    pokemini_io_write(&m, 0x49, 0x06, 0);
    unsigned high = 0;
    for (uint64_t c = 1; c <= 2000u; c++) {
        pokemini_catch_up(&m, c);
        high += (unsigned)pm_audio_drive(&m.audio);
    }
    CHECK_EQ(high, 1000u);
    m.audio.rules = PM_AUDIO_PM_COUNT16;
    m.timers.t[2].lo.count = 0x00;
    m.timers.t[2].hi.count = 0x04;
    CHECK(pm_audio_drive(&m.audio));
    m.timers.t[2].lo.count = 0x01;
    m.timers.t[2].pvt_l = 0x00;
    CHECK(!pm_audio_drive(&m.audio));
    m.audio.rules = 0;
    CHECK(pm_audio_drive(&m.audio));
}

TEST(audio_pokemini_offset_and_hiss_rules)
{
    boot(&m, mem);
    m.audio.rules = PM_AUDIO_PM_ALL;
    tone(&m, 0x08, 0x86, 100, 40, 3);
    CHECK_EQ(pm_audio_level(&m.audio) - (pm_audio_drive(&m.audio) ? PM_AUDIO_FULL : 0u), 40u * 0x1FFFu / 100u * 2u);
    pokemini_io_write(&m, 0x70, 0x01, 1);
    CHECK_EQ(pm_audio_level(&m.audio), 40u * 0x1FFFu / 100u * 2u);
    pokemini_io_write(&m, 0x71, 0x01, 1);
    CHECK_EQ(m.audio.pm_mul, 2u);
    pokemini_io_write(&m, 0x70, 0x00, 1);
    CHECK_EQ(m.audio.pm_mul, 1u);
    pokemini_io_write(&m, 0x4C, 0xFF, 1);
    pokemini_io_write(&m, 0x4D, 0x00, 1);
    CHECK_EQ(pm_audio_level(&m.audio), PM_AUDIO_HALF + 0x1FFEu);
    pokemini_io_write(&m, 0x4A, 0x7F, 1);
    CHECK(pm_audio_drive(&m.audio));
    m.audio.rules = 0;
    m.timers.t[2].hi.count = 0x01;
    CHECK(!pm_audio_drive(&m.audio));
}

static void reference(uint64_t clocks, uint64_t num, uint64_t den, int16_t *out, size_t *n)
{
    uint64_t span = PM_OSC1_HZ * den, filled = 0, sum = 0;
    *n = 0;
    uint32_t level = ref.audio.level;
    for (uint64_t c = 1; c <= clocks; c++) {
        uint64_t units = num;
        while (units) {
            uint64_t take = span - filled < units ? span - filled : units;
            sum += take * level;
            filled += take;
            units -= take;
            if (filled == span) {
                out[(*n)++] = (int16_t)((sum + span / 2u) / span);
                filled = sum = 0;
            }
        }
        pokemini_catch_up(&ref, c);
        level = ref.audio.level;
    }
}

static void check_stream(uint8_t scale, uint8_t mode, unsigned preset, unsigned pivot, uint64_t num, uint64_t den)
{
    enum { MAX = 4096 };
    static int16_t want[MAX], got[MAX];
    boot(&m, mem);
    boot(&ref, ref_mem);
    tone(&m, scale, mode, preset, pivot, 3);
    tone(&ref, scale, mode, preset, pivot, 3);
    CHECK_EQ(pm_audio_start(&m.audio, num, den), 0);
    uint64_t clocks = 40000;
    size_t n = 0;
    reference(clocks, num, den, want, &n);
    for (uint64_t c = 997; c <= clocks; c += 997)
        pokemini_catch_up(&m, c);
    pokemini_catch_up(&m, clocks);
    size_t k = pm_audio_take(&m.audio, got, MAX);
    CHECK_EQ(k, n);
    CHECK(memcmp(want, got, n * sizeof *got) == 0);
}

TEST(audio_stream_integrates_every_edge)
{
    check_stream(0x08, 0x86, 99, 49, 44100, 1);
    check_stream(0x08, 0x86, 9, 3, 48000, 1);
    check_stream(0x09, 0x86, 0x123, 0x0F0, 32000, 1);
    check_stream(0x88, 0x06, 0x0300, 0x0100, 44100, 1);
    check_stream(0x08, 0x86, 99, 49, 1000000, 3);
}

TEST(audio_stream_square_mean_and_ring)
{
    boot(&m, mem);
    tone(&m, 0x08, 0x86, 99, 49, 3);
    CHECK_EQ(pm_audio_start(&m.audio, 20000, 1), 0);
    pokemini_catch_up(&m, 200u * 10u);
    int16_t s[16];
    CHECK_EQ(pm_audio_take(&m.audio, s, 16), 10u);
    for (unsigned i = 0; i < 10u; i++)
        CHECK_EQ(s[i], 0x2000);
    pokemini_catch_up(&m, 200u * (10u + PM_AUDIO_RING + 5u));
    CHECK_EQ(m.audio.count, PM_AUDIO_RING);
    CHECK_EQ(m.audio.dropped, 5u);
    CHECK_EQ(pm_audio_start(&m.audio, 0, 1), 0);
    CHECK_EQ(m.audio.count, 0u);
    CHECK_EQ(pm_audio_start(&m.audio, 44100, 0), -1);
    CHECK_EQ(pm_audio_start(&m.audio, UINT64_C(1) << 33, 1), -1);
    CHECK_EQ(pm_audio_start(&m.audio, 88200, 2), 0);
    CHECK_EQ(m.audio.rate_num, 44100u);
}
