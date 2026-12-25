/**
 * @file sid_test.c
 * @brief The 6581 SID port: register read-back rules, OSC3 of a sawtooth
 * stepping by the frequency register, ENV3 attack and release shape and
 * duration (order of magnitude: attack 0 completes within 1500 to 3500 phi2
 * cycles, release 0 within 3000 to 15000, around the nominal 2 ms and 6 ms of
 * the data sheet), silence after release, pulse duty from the pulse width
 * registers measured on the samples (within 0.05), the noise LFSR changing
 * OSC3, the sample count per run (within 1 of cycles * 16 / the fixed-point
 * sample period, and within 0.2 percent of cycles * rate / clock, since the
 * period is truncated to an integer as floooh does), volume 0 silence and
 * determinism of the sample stream.
 */
#include "runner.h"
#include "sid.h"

#include <string.h>

#define CLOCK 985248
#define RATE 48000

static rl_sid sid;
static float samples[RL_SID_RING];
static size_t count;

static void begin(void)
{
    rl_sid_init(&sid, CLOCK, RATE, 1.0f);
    rl_sid_reset(&sid);
    count = 0;
}

static void drain(void)
{
    count += rl_sid_samples(&sid, samples + count, RL_SID_RING - count);
}

static void step(uint64_t cycles)
{
    uint64_t end = sid.cycle + cycles;
    while (sid.cycle < end) {
        uint64_t next = sid.cycle + 2000 < end ? sid.cycle + 2000 : end;
        rl_sid_run(&sid, next);
        drain();
    }
}

static void wr(unsigned reg, uint8_t value)
{
    rl_sid_write(&sid, reg, value);
}

static void voice_on(unsigned base, uint16_t freq, uint8_t ctrl, uint8_t atkdec, uint8_t susrel)
{
    wr(base + 0, (uint8_t)freq);
    wr(base + 1, (uint8_t)(freq >> 8));
    wr(base + 5, atkdec);
    wr(base + 6, susrel);
    wr(base + 4, ctrl);
}

static uint32_t hash_samples(const float *v, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        uint32_t bits;
        memcpy(&bits, &v[i], sizeof bits);
        for (int b = 0; b < 4; b++) {
            h = (h ^ ((bits >> (8 * b)) & 0xFF)) * 16777619u;
        }
    }
    return h;
}

TEST(sid_only_pot_osc3_env3_readable)
{
    begin();
    rl_sid_set_pot(&sid, 0x12, 0x34);
    wr(RL_SID_V1_FREQ_LO, 0x55);
    CHECK_EQ(rl_sid_read(&sid, RL_SID_V1_FREQ_LO), 0x55);
    CHECK_EQ(rl_sid_read(&sid, RL_SID_FC_LO), 0x55);
    CHECK_EQ(rl_sid_read(&sid, RL_SID_MODE_VOL), 0x55);
    CHECK_EQ(rl_sid_read(&sid, 29), 0x55);
    CHECK_EQ(rl_sid_read(&sid, RL_SID_POT_X), 0x12);
    CHECK_EQ(rl_sid_read(&sid, RL_SID_POT_Y), 0x34);
    CHECK_EQ(rl_sid_read(&sid, RL_SID_V1_FREQ_LO), 0);
    wr(RL_SID_V1_FREQ_LO, 0x66);
    CHECK_EQ(rl_sid_peek(&sid, RL_SID_V1_FREQ_LO), 0x66);
    CHECK_EQ(rl_sid_peek(&sid, RL_SID_V1_FREQ_LO), 0x66);
    CHECK_EQ(rl_sid_peek(&sid, RL_SID_ENV3), 0);
    CHECK_EQ(rl_sid_read(&sid, RL_SID_ENV3), 0);
    CHECK_EQ(rl_sid_peek(&sid, RL_SID_V1_FREQ_LO), 0);
    CHECK_EQ(rl_sid_peek(&sid, RL_SID_V1_FREQ_LO + 32), 0);
}

TEST(sid_write_only_read_decays_to_zero)
{
    begin();
    wr(RL_SID_V2_PW_LO, 0xA5);
    rl_sid_run(&sid, 0x1FFF);
    CHECK_EQ(rl_sid_peek(&sid, RL_SID_V2_PW_LO), 0xA5);
    rl_sid_run(&sid, 0x2001);
    CHECK_EQ(rl_sid_peek(&sid, RL_SID_V2_PW_LO), 0);
}

TEST(sid_osc3_sawtooth_steps_by_frequency)
{
    begin();
    const uint32_t freq = 0x2345;
    wr(RL_SID_MODE_VOL, 0x0F);
    voice_on(RL_SID_V3_FREQ_LO, (uint16_t)freq, RL_SID_CTRL_SAWTOOTH, 0x00, 0xF0);
    for (uint64_t n = 1; n <= 20000; n++) {
        rl_sid_run(&sid, n);
        if (n % 97 == 0 || n < 20) {
            uint32_t acc = (uint32_t)((n * freq) & 0xFFFFFF);
            CHECK_EQ(rl_sid_peek(&sid, RL_SID_OSC3), acc >> 16);
        }
    }
}

TEST(sid_env3_attack_rises_monotonic_in_about_two_ms)
{
    begin();
    wr(RL_SID_MODE_VOL, 0x0F);
    voice_on(RL_SID_V3_FREQ_LO, 0x1000, RL_SID_CTRL_TRIANGLE | RL_SID_CTRL_GATE, 0x00, 0xF0);
    unsigned prev = 0;
    uint64_t full = 0;
    for (uint64_t n = 1; n <= 6000; n++) {
        rl_sid_run(&sid, n);
        unsigned e = rl_sid_peek(&sid, RL_SID_ENV3);
        CHECK(e >= prev);
        prev = e;
        if (!full && e >= 0xFF) {
            full = n;
        }
    }
    CHECK(full >= 1500 && full <= 3500);
    CHECK_EQ(prev, 0xFF);
}

TEST(sid_env3_release_falls_monotonic)
{
    begin();
    wr(RL_SID_MODE_VOL, 0x0F);
    voice_on(RL_SID_V3_FREQ_LO, 0x1000, RL_SID_CTRL_TRIANGLE | RL_SID_CTRL_GATE, 0x00, 0xF0);
    rl_sid_run(&sid, 5000);
    CHECK_EQ(rl_sid_peek(&sid, RL_SID_ENV3), 0xFF);
    wr(RL_SID_V3_CTRL, RL_SID_CTRL_TRIANGLE);
    unsigned prev = 0xFF;
    uint64_t zero = 0;
    for (uint64_t n = 1; n <= 30000; n++) {
        rl_sid_run(&sid, 5000 + n);
        unsigned e = rl_sid_peek(&sid, RL_SID_ENV3);
        CHECK(e <= prev);
        prev = e;
        if (!zero && e == 0) {
            zero = n;
        }
    }
    CHECK(zero >= 3000 && zero <= 15000);
}

TEST(sid_gate_off_is_silent_after_release)
{
    begin();
    wr(RL_SID_MODE_VOL, 0x0F);
    voice_on(RL_SID_V1_FREQ_LO, 0x2000, RL_SID_CTRL_SAWTOOTH | RL_SID_CTRL_GATE, 0x00, 0xF0);
    step(10000);
    float peak = 0;
    for (size_t i = 0; i < count; i++) {
        float a = samples[i] < 0 ? -samples[i] : samples[i];
        peak = a > peak ? a : peak;
    }
    CHECK(peak > 0.01f);
    wr(RL_SID_V1_CTRL, RL_SID_CTRL_SAWTOOTH);
    step(40000);
    count = 0;
    step(10000);
    CHECK(count > 100);
    for (size_t i = 0; i < count; i++) {
        CHECK(samples[i] == 0.0f);
    }
}

static float duty_of(uint16_t pw)
{
    begin();
    wr(RL_SID_MODE_VOL, 0x0F);
    wr(RL_SID_V1_PW_LO, (uint8_t)pw);
    wr(RL_SID_V1_PW_HI, (uint8_t)(pw >> 8));
    voice_on(RL_SID_V1_FREQ_LO, 16777, RL_SID_CTRL_PULSE | RL_SID_CTRL_GATE, 0x00, 0xF0);
    step(10000);
    count = 0;
    step(40000);
    float peak = 0;
    for (size_t i = 0; i < count; i++) {
        peak = samples[i] > peak ? samples[i] : peak;
    }
    size_t high = 0;
    for (size_t i = 0; i < count; i++) {
        if (samples[i] > peak * 0.5f) {
            high++;
        }
    }
    return peak > 0 ? (float)high / (float)count : -1.0f;
}

TEST(sid_pulse_duty_follows_pulse_width)
{
    float d25 = duty_of(0xC00);
    float d50 = duty_of(0x800);
    float d75 = duty_of(0x400);
    CHECK(d25 > 0.20f && d25 < 0.30f);
    CHECK(d50 > 0.45f && d50 < 0.55f);
    CHECK(d75 > 0.70f && d75 < 0.80f);
}

TEST(sid_noise_lfsr_changes_osc3)
{
    begin();
    wr(RL_SID_MODE_VOL, 0x0F);
    voice_on(RL_SID_V3_FREQ_LO, 0x4000, RL_SID_CTRL_NOISE | RL_SID_CTRL_GATE, 0x00, 0xF0);
    unsigned seen[256] = {0};
    unsigned distinct = 0;
    for (int i = 1; i <= 200; i++) {
        rl_sid_run(&sid, (uint64_t)i * 1500);
        uint8_t v = rl_sid_peek(&sid, RL_SID_OSC3);
        if (!seen[v]++) {
            distinct++;
        }
    }
    CHECK(distinct >= 16);
}

TEST(sid_sample_count_matches_rate)
{
    begin();
    const uint64_t cycles = 985248;
    uint64_t total = 0;
    float out[512];
    for (uint64_t c = 1000; c <= cycles; c += 1000) {
        rl_sid_run(&sid, c);
        total += rl_sid_samples(&sid, out, 512);
    }
    rl_sid_run(&sid, cycles);
    total += rl_sid_samples(&sid, out, 512);
    uint64_t period = (uint64_t)sid.sample_period;
    uint64_t exact = cycles * 16 / period;
    CHECK(total + 1 >= exact && total <= exact + 1);
    uint64_t nominal = cycles * RATE / CLOCK;
    uint64_t diff = total > nominal ? total - nominal : nominal - total;
    CHECK(diff * 500 <= nominal);
    CHECK_EQ(sid.dropped, 0);
}

TEST(sid_ring_drops_oldest_when_not_drained)
{
    begin();
    rl_sid_run(&sid, 400000);
    CHECK(sid.dropped > 0);
    CHECK_EQ(sid.ring_len, RL_SID_RING);
    float out[16];
    CHECK_EQ(rl_sid_samples(&sid, out, 16), 16);
    CHECK_EQ(sid.ring_len, RL_SID_RING - 16);
}

TEST(sid_volume_zero_is_silent)
{
    begin();
    wr(RL_SID_MODE_VOL, 0x00);
    voice_on(RL_SID_V1_FREQ_LO, 0x2000, RL_SID_CTRL_SAWTOOTH | RL_SID_CTRL_GATE, 0x00, 0xF0);
    voice_on(RL_SID_V2_FREQ_LO, 0x1234, RL_SID_CTRL_PULSE | RL_SID_CTRL_GATE, 0x00, 0xF0);
    step(20000);
    CHECK(count > 100);
    for (size_t i = 0; i < count; i++) {
        CHECK(samples[i] == 0.0f);
    }
}

static uint32_t scripted_hash(void)
{
    begin();
    wr(RL_SID_MODE_VOL, 0x1F);
    wr(RL_SID_RES_FILT, 0x47);
    wr(RL_SID_FC_HI, 0x30);
    voice_on(RL_SID_V1_FREQ_LO, 0x1CD6, RL_SID_CTRL_SAWTOOTH | RL_SID_CTRL_GATE, 0x29, 0xA6);
    voice_on(RL_SID_V2_FREQ_LO, 0x0E6B, RL_SID_CTRL_PULSE | RL_SID_CTRL_SYNC | RL_SID_CTRL_GATE, 0x08, 0x88);
    voice_on(RL_SID_V3_FREQ_LO, 0x2F00, RL_SID_CTRL_TRIANGLE | RL_SID_CTRL_RINGMOD | RL_SID_CTRL_GATE, 0x44, 0x64);
    uint32_t h = 2166136261u;
    for (int i = 0; i < 20; i++) {
        count = 0;
        step(7000);
        wr(RL_SID_FC_HI, (uint8_t)(0x30 + i * 4));
        h ^= hash_samples(samples, count);
        h *= 16777619u;
    }
    return h;
}

TEST(sid_same_writes_give_same_samples)
{
    uint32_t a = scripted_hash();
    uint32_t b = scripted_hash();
    CHECK_EQ(a, b);
    CHECK(a != 2166136261u);
}
