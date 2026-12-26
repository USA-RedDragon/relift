/**
 * @file sid_test.c
 * @brief The SID, both models: data bus readback and per-bit fading, OSC3 of a
 * sawtooth stepping by the frequency register, exact OSC3 values of the pure
 * and combined waveforms at fixed accumulator points, ENV3 attack, decay to
 * sustain and release timing in exact cycles from the rate periods and the
 * exponential divider breakpoints, the ADSR delay bug (a lowered rate waits
 * for the 15-bit counter to wrap), the envelope wrap when the gate toggles
 * before the counter is clocked, a one-cycle GATE pulse in release (the
 * exponential divider count is kept and the decay rate stays selected until
 * the next sustain/release write), a GATE edge that lands on a rate counter
 * match (the pending step and a scheduled one both count down) or one cycle
 * before a divider-1 step (the gate is sampled a cycle late, so release
 * stays selected), the noise LFSR sequence and its test-bit
 * shift, hard sync and ring modulation on OSC3, pulse duty, silence at volume
 * 0 and after release on the 8580, the 6581's $D418 DC step against the
 * 8580's none, the filter's DC response per mode and model, the sample count
 * per run and the determinism hash of a scripted stream per model.
 */
#include "runner.h"
#include "sid.h"

#include <stdlib.h>
#include <string.h>

#define CLOCK 985248
#define RATE 48000

static rl_sid *sid;
static float samples[RL_SID_RING];
static size_t count;

static void begin_model(rl_sid_model model)
{
    if (!sid) {
        sid = malloc(sizeof *sid);
    }
    rl_sid_init(sid, CLOCK, RATE, 1.0f);
    rl_sid_set_model(sid, model);
    rl_sid_reset(sid);
    count = 0;
}

static void begin(void)
{
    begin_model(RL_SID_MODEL_6581);
}

static void settle(void)
{
    for (unsigned v = 0; v < 3; v++) {
        rl_sid_write(sid, v * 7 + 6, 0x00);
        rl_sid_write(sid, v * 7 + 4, RL_SID_CTRL_TEST);
    }
    rl_sid_run(sid, sid->cycle + 40000);
    for (unsigned v = 0; v < 3; v++) {
        rl_sid_write(sid, v * 7 + 4, 0);
    }
    rl_sid_run(sid, sid->cycle + 1);
    while (rl_sid_samples(sid, samples, RL_SID_RING) > 0) {
    }
    count = 0;
}

static void drain(void)
{
    count += rl_sid_samples(sid, samples + count, RL_SID_RING - count);
}

static void step(uint64_t cycles)
{
    uint64_t end = sid->cycle + cycles;
    while (sid->cycle < end) {
        uint64_t next = sid->cycle + 2000 < end ? sid->cycle + 2000 : end;
        rl_sid_run(sid, next);
        drain();
    }
}

static void wr(unsigned reg, uint8_t value)
{
    rl_sid_write(sid, reg, value);
}

static void voice_on(unsigned base, uint16_t freq, uint8_t ctrl, uint8_t atkdec, uint8_t susrel)
{
    wr(base + 0, (uint8_t)freq);
    wr(base + 1, (uint8_t)(freq >> 8));
    wr(base + 5, atkdec);
    wr(base + 6, susrel);
    wr(base + 4, ctrl);
}

static uint32_t hash_samples(const float *v, size_t n, uint32_t h)
{
    for (size_t i = 0; i < n; i++) {
        uint32_t bits;
        memcpy(&bits, &v[i], sizeof bits);
        for (int b = 0; b < 4; b++) {
            h = (h ^ ((bits >> (8 * b)) & 0xFF)) * 16777619u;
        }
    }
    return h;
}

static float mean_of_samples(void)
{
    double s = 0.0;
    for (size_t i = 0; i < count; i++) {
        s += samples[i];
    }
    return count ? (float)(s / (double)count) : 0.0f;
}

TEST(sid_readable_registers_and_data_bus)
{
    begin();
    rl_sid_set_pot(sid, 0x12, 0x34);
    wr(RL_SID_V1_FREQ_LO, 0x55);
    CHECK_EQ(rl_sid_read(sid, RL_SID_V1_FREQ_LO), 0x55);
    CHECK_EQ(rl_sid_read(sid, RL_SID_FC_LO), 0x55);
    CHECK_EQ(rl_sid_read(sid, 29), 0x55);
    CHECK_EQ(rl_sid_read(sid, RL_SID_POT_X), 0x12);
    CHECK_EQ(rl_sid_read(sid, RL_SID_V1_FREQ_LO), 0x12);
    CHECK_EQ(rl_sid_read(sid, RL_SID_POT_Y), 0x34);
    CHECK_EQ(rl_sid_peek(sid, RL_SID_MODE_VOL + 32), 0x34);
    wr(RL_SID_V1_FREQ_LO, 0x66);
    CHECK_EQ(rl_sid_peek(sid, RL_SID_ENV3), 0xAA);
    CHECK_EQ(rl_sid_peek(sid, RL_SID_V1_FREQ_LO), 0x66);
    CHECK_EQ(rl_sid_read(sid, RL_SID_ENV3), 0xAA);
    CHECK_EQ(rl_sid_peek(sid, RL_SID_V1_FREQ_LO), 0xAA);
}

TEST(sid_data_bus_bits_fade_one_by_one)
{
    begin();
    wr(RL_SID_V2_PW_LO, 0xFF);
    rl_sid_run(sid, 11);
    CHECK_EQ(rl_sid_peek(sid, RL_SID_V2_PW_LO), 0xFF);
    rl_sid_run(sid, 12);
    CHECK_EQ(rl_sid_peek(sid, RL_SID_V2_PW_LO), 0xFE);
    rl_sid_run(sid, 7680);
    CHECK_EQ(rl_sid_peek(sid, RL_SID_V2_PW_LO), 0xEE);
    rl_sid_run(sid, 43007);
    CHECK_EQ(rl_sid_peek(sid, RL_SID_V2_PW_LO), 0x80);
    rl_sid_run(sid, 43008);
    CHECK_EQ(rl_sid_peek(sid, RL_SID_V2_PW_LO), 0);
}

static void check_saw_osc3(rl_sid_model model)
{
    begin_model(model);
    CHECK_EQ(rl_sid_peek(sid, RL_SID_ENV3), 0xAA);
    settle();
    CHECK_EQ(rl_sid_peek(sid, RL_SID_ENV3), 0);
    const uint32_t freq = 0x2345;
    uint64_t t0 = sid->cycle;
    voice_on(RL_SID_V3_FREQ_LO, (uint16_t)freq, RL_SID_CTRL_SAWTOOTH, 0x00, 0xF0);
    uint64_t lag = model == RL_SID_MODEL_8580 ? 1u : 0u;
    for (uint64_t n = 1; n <= 20000; n++) {
        rl_sid_run(sid, t0 + n);
        if (n % 97 == 0 || n < 20) {
            uint32_t acc = (uint32_t)(((n - lag) * freq) & 0xFFFFFF);
            CHECK_EQ(rl_sid_peek(sid, RL_SID_OSC3), acc >> 16);
        }
    }
}

TEST(sid_osc3_sawtooth_steps_by_frequency_both_models)
{
    check_saw_osc3(RL_SID_MODEL_6581);
    check_saw_osc3(RL_SID_MODEL_8580);
}

static uint8_t osc3_at(rl_sid_model model, uint8_t wave, uint32_t acc_target, uint16_t pw)
{
    begin_model(model);
    wr(RL_SID_V3_PW_LO, (uint8_t)pw);
    wr(RL_SID_V3_PW_HI, (uint8_t)(pw >> 8));
    wr(RL_SID_V3_CTRL, RL_SID_CTRL_TEST);
    rl_sid_run(sid, 2);
    wr(RL_SID_V3_FREQ_LO, (uint8_t)(acc_target >> 8));
    wr(RL_SID_V3_FREQ_HI, (uint8_t)(acc_target >> 16));
    wr(RL_SID_V3_CTRL, wave);
    rl_sid_run(sid, 2 + 256);
    wr(RL_SID_V3_FREQ_LO, 0);
    wr(RL_SID_V3_FREQ_HI, 0);
    rl_sid_run(sid, 2 + 256 + 4);
    return rl_sid_peek(sid, RL_SID_OSC3);
}

TEST(sid_osc3_pure_waveform_values)
{
    for (int m = 0; m < 2; m++) {
        rl_sid_model model = (rl_sid_model)m;
        CHECK_EQ(osc3_at(model, RL_SID_CTRL_SAWTOOTH, 0x123400, 0), 0x12);
        CHECK_EQ(osc3_at(model, RL_SID_CTRL_SAWTOOTH, 0xFEDC00, 0), 0xFE);
        CHECK_EQ(osc3_at(model, RL_SID_CTRL_TRIANGLE, 0x123400, 0), 0x24);
        CHECK_EQ(osc3_at(model, RL_SID_CTRL_TRIANGLE, 0x923400, 0), 0xDB);
        CHECK_EQ(osc3_at(model, RL_SID_CTRL_PULSE, 0x800000, 0x900), 0x00);
        CHECK_EQ(osc3_at(model, RL_SID_CTRL_PULSE, 0xA00000, 0x900), 0xFF);
    }
}

TEST(sid_osc3_combined_ts_6581)
{
    CHECK_EQ(osc3_at(RL_SID_MODEL_6581, RL_SID_CTRL_SAWTOOTH | RL_SID_CTRL_TRIANGLE, 0x7FF000, 0), 0x3F);
}

TEST(sid_osc3_combined_ts_6581_mid)
{
    CHECK_EQ(osc3_at(RL_SID_MODEL_6581, RL_SID_CTRL_SAWTOOTH | RL_SID_CTRL_TRIANGLE, 0x3FF000, 0), 0x1F);
}

TEST(sid_osc3_combined_ps_6581)
{
    CHECK_EQ(osc3_at(RL_SID_MODEL_6581, RL_SID_CTRL_PULSE | RL_SID_CTRL_SAWTOOTH, 0xFFF000, 0), 0x7F);
}

TEST(sid_osc3_combined_ps_8580)
{
    CHECK_EQ(osc3_at(RL_SID_MODEL_8580, RL_SID_CTRL_PULSE | RL_SID_CTRL_SAWTOOTH, 0xFFF000, 0), 0xFF);
}

TEST(sid_osc3_combined_pt_6581)
{
    CHECK_EQ(osc3_at(RL_SID_MODEL_6581, RL_SID_CTRL_PULSE | RL_SID_CTRL_TRIANGLE, 0x7FF000, 0), 0xFF);
}

TEST(sid_osc3_combined_pst_6581)
{
    CHECK_EQ(osc3_at(RL_SID_MODEL_6581, RL_SID_CTRL_PULSE | RL_SID_CTRL_SAWTOOTH | RL_SID_CTRL_TRIANGLE, 0xFFF000, 0), 0x7F);
}

TEST(sid_osc3_combined_ts_8580)
{
    CHECK_EQ(osc3_at(RL_SID_MODEL_8580, RL_SID_CTRL_SAWTOOTH | RL_SID_CTRL_TRIANGLE, 0x7FF000, 0), 0x7F);
}

static uint64_t cycles_until_env3(uint8_t target, uint64_t limit, bool equal)
{
    uint64_t start = sid->cycle;
    for (uint64_t n = 1; n <= limit; n++) {
        rl_sid_run(sid, start + n);
        uint8_t e = rl_sid_peek(sid, RL_SID_ENV3);
        if (equal ? e == target : e != target) {
            return n;
        }
    }
    return 0;
}

TEST(sid_env3_attack_steps_every_rate_period)
{
    static const uint16_t period[16] = {
        9, 32, 63, 95, 149, 220, 267, 313, 392, 977, 1954, 3126, 3907, 11720, 19532, 31251
    };
    for (int m = 0; m < 2; m++) {
        for (int a = 0; a < 4; a++) {
            begin_model((rl_sid_model)m);
            settle();
            voice_on(RL_SID_V3_FREQ_LO, 0, RL_SID_CTRL_GATE, (uint8_t)(a << 4), 0xF0);
            uint64_t first = cycles_until_env3(1, 100000, true);
            uint64_t second = cycles_until_env3(2, 100000, true);
            CHECK(first >= 1 && first <= 32767u + period[a] + 2u);
            CHECK_EQ(second, period[a]);
            uint64_t rest = cycles_until_env3(0xFF, 300000, true);
            CHECK_EQ(rest, (uint64_t)period[a] * 253u);
        }
    }
}

TEST(sid_env3_decay_and_release_follow_exponential_divider)
{
    static const uint8_t bp[] = { 0x5D, 0x36, 0x1A, 0x0E, 0x06, 0x00 };
    static const uint8_t div[] = { 1, 2, 4, 8, 16, 30 };
    begin();
    settle();
    voice_on(RL_SID_V3_FREQ_LO, 0, RL_SID_CTRL_GATE, 0x00, 0x00);
    CHECK(cycles_until_env3(0xFF, 3000, true) > 0);
    wr(RL_SID_V3_CTRL, 0);
    uint64_t total = 0;
    uint8_t from = 0xFF;
    for (int i = 0; i < 6; i++) {
        uint64_t n = cycles_until_env3(bp[i], 400000, true);
        CHECK(n > 0);
        uint64_t steps = (uint64_t)(from - bp[i]);
        uint64_t expect = steps * 9u * div[i];
        CHECK(n + 40 >= expect && n <= expect + 300);
        total += n;
        from = bp[i];
    }
    CHECK(total > 9u * 250u);
    CHECK_EQ(cycles_until_env3(0, 100000, false), 0);
}

TEST(sid_env3_decay_holds_at_sustain)
{
    begin_model(RL_SID_MODEL_8580);
    settle();
    voice_on(RL_SID_V3_FREQ_LO, 0, RL_SID_CTRL_GATE, 0x00, 0x80);
    CHECK(cycles_until_env3(0xFF, 3000, true) > 0);
    CHECK(cycles_until_env3(0x88, 20000, true) > 0);
    rl_sid_run(sid, sid->cycle + 50000);
    CHECK_EQ(rl_sid_peek(sid, RL_SID_ENV3), 0x88);
}

TEST(sid_adsr_delay_bug_waits_for_counter_wrap)
{
    begin();
    settle();
    voice_on(RL_SID_V3_FREQ_LO, 0, RL_SID_CTRL_GATE, 0xF0, 0xF0);
    rl_sid_run(sid, sid->cycle + 1000);
    CHECK_EQ(rl_sid_peek(sid, RL_SID_ENV3), 0);
    wr(RL_SID_V3_ATKDEC, 0x00);
    uint64_t n = cycles_until_env3(1, 40000, true);
    CHECK(n > 9);
    CHECK(n <= 32767 + 9);
    begin();
    settle();
    voice_on(RL_SID_V3_FREQ_LO, 0, RL_SID_CTRL_GATE, 0xF0, 0xF0);
    rl_sid_run(sid, sid->cycle + 5);
    wr(RL_SID_V3_ATKDEC, 0x00);
    n = cycles_until_env3(1, 40000, true);
    CHECK(n > 0 && n <= 32767 + 9);
}

TEST(sid_envelope_wraps_when_gate_toggles_at_zero)
{
    begin();
    settle();
    voice_on(RL_SID_V3_FREQ_LO, 0, RL_SID_CTRL_GATE, 0x00, 0x00);
    wr(RL_SID_V3_CTRL, 0);
    rl_sid_run(sid, sid->cycle + 200);
    CHECK(rl_sid_peek(sid, RL_SID_ENV3) > 0xC0);
}

static bool run_until_env_phase(uint8_t curve_count, uint16_t rate_phase, uint64_t limit)
{
    const rl_sid_voice *v = &sid->voice[2];
    for (uint64_t n = 0; n < limit; n++) {
        if (v->curve_count == curve_count && v->rate_phase == rate_phase && !v->rate_matched) {
            return true;
        }
        rl_sid_run(sid, sid->cycle + 1);
    }
    return false;
}

static void env3_change_times(uint64_t *t, int n, uint64_t limit)
{
    uint64_t start = sid->cycle;
    uint8_t last = rl_sid_peek(sid, RL_SID_ENV3);
    int k = 0;
    while (k < n && sid->cycle < start + limit) {
        rl_sid_run(sid, sid->cycle + 1);
        uint8_t e = rl_sid_peek(sid, RL_SID_ENV3);
        if (e != last) {
            CHECK_EQ(e, (uint8_t)(last - 1u));
            t[k++] = sid->cycle - start;
            last = e;
        }
    }
    CHECK_EQ(k, n);
}

static void gate_pulse_one_cycle(void)
{
    wr(RL_SID_V3_CTRL, RL_SID_CTRL_GATE);
    rl_sid_run(sid, sid->cycle + 1);
    wr(RL_SID_V3_CTRL, 0);
}

TEST(sid_env3_one_cycle_gate_pulse_in_release)
{
    for (int m = 0; m < 2; m++) {
        uint64_t t[4];
        begin_model((rl_sid_model)m);
        settle();
        voice_on(RL_SID_V3_FREQ_LO, 0, RL_SID_CTRL_GATE, 0x06, 0x46);
        rl_sid_run(sid, sid->cycle + 120000);
        CHECK_EQ(rl_sid_peek(sid, RL_SID_ENV3), 0x44);
        wr(RL_SID_V3_CTRL, 0);
        CHECK(run_until_env_phase(1, 100, 4000));
        gate_pulse_one_cycle();
        env3_change_times(t, 4, 4000);
        CHECK(t[0] <= 267u - 100u + 4u);
        CHECK_EQ(t[1] - t[0], 2u * 267u);
        CHECK_EQ(t[2] - t[1], 2u * 267u);
        CHECK_EQ(t[3] - t[2], 2u * 267u);

        begin_model((rl_sid_model)m);
        settle();
        voice_on(RL_SID_V3_FREQ_LO, 0, RL_SID_CTRL_GATE, 0x13, 0x85);
        rl_sid_run(sid, sid->cycle + 60000);
        CHECK_EQ(rl_sid_peek(sid, RL_SID_ENV3), 0x88);
        wr(RL_SID_V3_CTRL, 0);
        rl_sid_run(sid, sid->cycle + 2000);
        CHECK(run_until_env_phase(0, 50, 4000));
        gate_pulse_one_cycle();
        env3_change_times(t, 4, 4000);
        CHECK(t[0] <= 95u - 50u + 4u);
        CHECK_EQ(t[1] - t[0], 95u);
        CHECK_EQ(t[2] - t[1], 95u);
        CHECK_EQ(t[3] - t[2], 95u);
        wr(RL_SID_V3_SUSREL, 0x85);
        env3_change_times(t, 3, 4000);
        CHECK_EQ(t[1] - t[0], 220u);
        CHECK_EQ(t[2] - t[1], 220u);
    }
}

/** @brief Runs voice 3 until its envelope sits at the state edge, with divider period 1 and env3 between 0x70 and 0xF0. */
static bool run_until_gate_edge(bool matched, uint8_t curve_delay, uint64_t limit)
{
    const rl_sid_voice *v = &sid->voice[2];
    for (uint64_t n = 0; n < limit; n++) {
        if (v->rate_matched == matched && v->curve_delay == curve_delay && !v->amp_delay && v->curve_div == 1
            && !v->queued_div && v->env > 0x70 && v->env < 0xF0) {
            return true;
        }
        rl_sid_run(sid, sid->cycle + 1);
    }
    return false;
}

TEST(sid_env3_gate_edge_on_rate_match_and_divider_step)
{
    for (int m = 0; m < 2; m++) {
        uint64_t t[5];
        begin_model((rl_sid_model)m);
        settle();
        voice_on(RL_SID_V3_FREQ_LO, 0, RL_SID_CTRL_GATE, 0x00, 0x00);
        CHECK(cycles_until_env3(0xFF, 3000, true) > 0);
        wr(RL_SID_V3_CTRL, 0);
        CHECK(run_until_gate_edge(true, 0, 400));
        gate_pulse_one_cycle();
        env3_change_times(t, 5, 400);
        CHECK_EQ(t[0], 2u);
        CHECK_EQ(t[1], 4u);
        CHECK_EQ(t[2], 12u);
        CHECK_EQ(t[3] - t[2], 9u);
        CHECK_EQ(t[4] - t[3], 9u);

        begin_model((rl_sid_model)m);
        settle();
        voice_on(RL_SID_V3_FREQ_LO, 0, RL_SID_CTRL_GATE, 0x00, 0x01);
        CHECK(cycles_until_env3(0xFF, 3000, true) > 0);
        wr(RL_SID_V3_CTRL, 0);
        CHECK(run_until_gate_edge(false, 1, 2000));
        gate_pulse_one_cycle();
        env3_change_times(t, 4, 400);
        CHECK_EQ(t[0], 2u);
        CHECK_EQ(t[1] - t[0], 32u);
        CHECK_EQ(t[2] - t[1], 32u);
        CHECK_EQ(t[3] - t[2], 32u);
    }
}

TEST(sid_noise_lfsr_and_test_bit)
{
    for (int m = 0; m < 2; m++) {
        begin_model((rl_sid_model)m);
        voice_on(RL_SID_V3_FREQ_LO, 0x4000, RL_SID_CTRL_NOISE, 0x00, 0xF0);
        unsigned seen[256] = { 0 };
        unsigned distinct = 0;
        for (int i = 1; i <= 200; i++) {
            rl_sid_run(sid, (uint64_t)i * 1500);
            uint8_t v = rl_sid_peek(sid, RL_SID_OSC3);
            if (!seen[v]++) {
                distinct++;
            }
        }
        CHECK(distinct >= 64);
        begin_model((rl_sid_model)m);
        wr(RL_SID_V3_CTRL, RL_SID_CTRL_NOISE);
        rl_sid_run(sid, 2);
        CHECK_EQ(rl_sid_peek(sid, RL_SID_OSC3), 0xFE);
        wr(RL_SID_V3_CTRL, RL_SID_CTRL_NOISE | RL_SID_CTRL_TEST);
        rl_sid_run(sid, 5);
        wr(RL_SID_V3_CTRL, RL_SID_CTRL_NOISE);
        rl_sid_run(sid, 9);
        CHECK_EQ(rl_sid_peek(sid, RL_SID_OSC3), 0xFE);
    }
}

TEST(sid_hard_sync_and_ring_modulation_on_osc3)
{
    begin();
    settle();
    uint64_t t0 = sid->cycle;
    voice_on(RL_SID_V2_FREQ_LO, 0x8000, RL_SID_CTRL_SAWTOOTH, 0x00, 0xF0);
    voice_on(RL_SID_V3_FREQ_LO, 0x0100, RL_SID_CTRL_SAWTOOTH | RL_SID_CTRL_SYNC, 0x00, 0xF0);
    uint8_t max = 0;
    for (uint64_t n = 1; n <= 4000; n++) {
        rl_sid_run(sid, t0 + n);
        uint8_t v = rl_sid_peek(sid, RL_SID_OSC3);
        max = v > max ? v : max;
    }
    CHECK(max <= 0x02);
    for (int ring = 0; ring < 2; ring++) {
        begin();
        settle();
        t0 = sid->cycle;
        wr(RL_SID_V2_CTRL, RL_SID_CTRL_TEST);
        voice_on(RL_SID_V3_FREQ_LO, 0x1000, (uint8_t)(RL_SID_CTRL_TRIANGLE | (ring ? RL_SID_CTRL_RINGMOD : 0)), 0x00, 0xF0);
        rl_sid_run(sid, t0 + 0x100);
        CHECK_EQ(rl_sid_peek(sid, RL_SID_OSC3), ring ? 0xDF : 0x20);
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
    float peak = -1e9f, low = 1e9f;
    for (size_t i = 0; i < count; i++) {
        peak = samples[i] > peak ? samples[i] : peak;
        low = samples[i] < low ? samples[i] : low;
    }
    size_t high = 0;
    for (size_t i = 0; i < count; i++) {
        if (samples[i] > (peak + low) * 0.5f) {
            high++;
        }
    }
    return peak > low ? (float)high / (float)count : -1.0f;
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

TEST(sid_volume_zero_and_8580_release_are_silent)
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
    begin_model(RL_SID_MODEL_8580);
    settle();
    wr(RL_SID_MODE_VOL, 0x0F);
    voice_on(RL_SID_V1_FREQ_LO, 0x2000, RL_SID_CTRL_SAWTOOTH | RL_SID_CTRL_GATE, 0x00, 0xF0);
    step(10000);
    wr(RL_SID_V1_CTRL, RL_SID_CTRL_SAWTOOTH);
    step(40000);
    count = 0;
    step(10000);
    float peak = 0.0f;
    for (size_t i = 0; i < count; i++) {
        float a = samples[i] < 0 ? -samples[i] : samples[i];
        peak = a > peak ? a : peak;
    }
    CHECK(peak < 0.01f);
}

static float volume_step(rl_sid_model model)
{
    begin_model(model);
    settle();
    wr(RL_SID_MODE_VOL, 0x00);
    step(2000);
    count = 0;
    wr(RL_SID_MODE_VOL, 0x0F);
    step(200);
    return mean_of_samples();
}

TEST(sid_d418_digi_step_is_loud_on_6581_and_silent_on_8580)
{
    float a = volume_step(RL_SID_MODEL_6581);
    float b = volume_step(RL_SID_MODEL_8580);
    CHECK(a > 0.05f);
    CHECK(b < 0.01f && b > -0.01f);
}

static float filtered_dc(rl_sid_model model, uint8_t mode, uint8_t fc_hi)
{
    begin_model(model);
    wr(RL_SID_FC_HI, fc_hi);
    wr(RL_SID_RES_FILT, 0x01);
    wr(RL_SID_MODE_VOL, (uint8_t)(mode << 4 | 0x0F));
    wr(RL_SID_V1_PW_HI, 0x00);
    voice_on(RL_SID_V1_FREQ_LO, 0, RL_SID_CTRL_PULSE | RL_SID_CTRL_GATE, 0x00, 0xF0);
    step(3000);
    sid->an.ext_hp_k = 0.0f;
    step(20000);
    count = 0;
    step(5000);
    return mean_of_samples();
}

TEST(sid_filter_dc_response_per_mode)
{
    for (int m = 0; m < 2; m++) {
        float base = filtered_dc((rl_sid_model)m, 0, 0x80);
        float lp = filtered_dc((rl_sid_model)m, RL_SID_FILTER_LP, 0x80) - base;
        float bp = filtered_dc((rl_sid_model)m, RL_SID_FILTER_BP, 0x80) - base;
        float hp = filtered_dc((rl_sid_model)m, RL_SID_FILTER_HP, 0x80) - base;
        float lpa = lp < 0 ? -lp : lp;
        float bpa = bp < 0 ? -bp : bp;
        float hpa = hp < 0 ? -hp : hp;
        CHECK(lpa > 0.02f);
        CHECK(bpa < lpa * 0.01f);
        CHECK(hpa < lpa * 0.01f);
    }
}

TEST(sid_sample_count_matches_rate)
{
    begin();
    const uint64_t cycles = 985248;
    uint64_t total = 0;
    float out[512];
    for (uint64_t c = 1000; c <= cycles; c += 1000) {
        rl_sid_run(sid, c);
        total += rl_sid_samples(sid, out, 512);
    }
    rl_sid_run(sid, cycles);
    total += rl_sid_samples(sid, out, 512);
    CHECK_EQ(total, cycles * RATE / CLOCK);
    CHECK_EQ(sid->dropped, 0);
}

TEST(sid_ring_drops_oldest_when_not_drained)
{
    begin();
    rl_sid_run(sid, 400000);
    CHECK(sid->dropped > 0);
    CHECK_EQ(sid->ring_len, RL_SID_RING);
    float out[16];
    CHECK_EQ(rl_sid_samples(sid, out, 16), 16);
    CHECK_EQ(sid->ring_len, RL_SID_RING - 16);
}

static uint32_t scripted_hash(rl_sid_model model)
{
    begin_model(model);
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
        wr(RL_SID_V1_CTRL, (uint8_t)(0x31 + (i & 6) * 0x10));
        h = hash_samples(samples, count, h);
    }
    return h;
}

TEST(sid_same_writes_give_same_samples_per_model)
{
    uint32_t a = scripted_hash(RL_SID_MODEL_6581);
    uint32_t b = scripted_hash(RL_SID_MODEL_6581);
    uint32_t c = scripted_hash(RL_SID_MODEL_8580);
    uint32_t d = scripted_hash(RL_SID_MODEL_8580);
    CHECK_EQ(a, b);
    CHECK_EQ(c, d);
    CHECK(a != c);
    CHECK(a != 2166136261u);
}
