/**
 * @file sid.c
 * @brief MOS 6581 SID: a C port of floooh's m6581.h (floooh/chips at commit
 * 7ef8776f637a, zlib, based on tedplay under the Unlicense), an altered source
 * version; see NOTICE and sid.h.
 */
#include "sid.h"

#include <string.h>

#define SID_FIXEDPOINT_SCALE 16
#define SID_BIT(val, bitnr) (((val) >> (bitnr)) & 1)

static const uint32_t rate_count_period[16] = {
    0x7F00, 0x0006, 0x003C, 0x0330, 0x20C0, 0x6755, 0x3800, 0x500E,
    0x1212, 0x0222, 0x1848, 0x59B8, 0x3840, 0x77E2, 0x7625, 0x0A93
};

static const uint8_t env_gen_dr_divisors[256] = {
    30,30,30,30,30,30,16,16,16,16,16,16,16,16,8,8,
    8,8,8,8,8,8,8,8,8,8,4,4,4,4,4,4,
    4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,
    4,4,4,4,4,4,2,2,2,2,2,2,2,2,2,2,
    2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,
    2,2,2,2,2,2,2,2,2,2,2,2,2,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1
};

static float cutoff_freq(unsigned i)
{
    float x = (float)i / 8.0f;
    float cf = -0.0156f * x * x + 48.473f * x - 45.074f;
    return cf <= 0 ? 0 : cf;
}

static void init_voice(rl_sid_voice *v)
{
    memset(v, 0, sizeof(*v));
    v->noise_shift = 0x007FFFFC;
    v->env_state = RL_SID_ENV_FROZEN;
    v->env_counter = 0x7FFF;
}

static void set_filter_cutoff(rl_sid_filter *f)
{
    const float freq_domain_div_coeff = 2.0f * 3.14159265358979323846f * 1.048576f;
    f->w0 = (int)(cutoff_freq(f->cutoff) * freq_domain_div_coeff);
    const float nyquist_freq = (float)f->nyquist_freq;
    const float max_cutoff = nyquist_freq > 16000.0f ? 16000.0f : nyquist_freq;
    const int w0_max_dt = (int)(max_cutoff * freq_domain_div_coeff);
    if (f->w0 > w0_max_dt) {
        f->w0 = w0_max_dt;
    }
}

static void set_resonance(rl_sid_filter *f)
{
    f->resonance_coeff_div_1024 = (int)(1024.0f / (0.707f + 1.9f * ((float)f->resonance) / 15.0f) + 0.5f);
}

static void init_filter(rl_sid_filter *f, int sound_hz)
{
    memset(f, 0, sizeof(*f));
    f->nyquist_freq = sound_hz / 2;
    set_filter_cutoff(f);
    set_resonance(f);
}

void rl_sid_init(rl_sid *s, int clock_hz, int rate, float magnitude)
{
    memset(s, 0, sizeof(*s));
    s->sound_hz = rate;
    s->sample_period = (clock_hz * SID_FIXEDPOINT_SCALE) / rate;
    s->sample_counter = s->sample_period;
    s->sample_mag = magnitude;
    s->sample_accum_count = 1.0f;
    for (int i = 0; i < 3; i++) {
        init_voice(&s->voice[i]);
    }
    init_filter(&s->filter, s->sound_hz);
}

void rl_sid_reset(rl_sid *s)
{
    s->bus_value = 0;
    s->bus_decay = 0x2000;
    for (int i = 0; i < 3; i++) {
        init_voice(&s->voice[i]);
    }
    init_filter(&s->filter, s->sound_hz);
    s->sample_counter = s->sample_period;
    s->sample_accum = 0.0f;
    s->sample_accum_count = 1.0f;
}

static void set_freq_lo(rl_sid_voice *v, uint8_t data)
{
    v->freq = (uint16_t)((v->freq & 0xFF00) | data);
}

static void set_freq_hi(rl_sid_voice *v, uint8_t data)
{
    v->freq = (uint16_t)((data << 8) | (v->freq & 0x00FF));
}

static void set_pw_lo(rl_sid_voice *v, uint8_t data)
{
    v->pulse_width = (uint16_t)((v->pulse_width & 0x0F00) | data);
}

static void set_pw_hi(rl_sid_voice *v, uint8_t data)
{
    v->pulse_width = (uint16_t)(((data & 0x0F) << 8) | (v->pulse_width & 0x00FF));
}

static void set_atkdec(rl_sid_voice *v, uint8_t data)
{
    v->env_attack_add = data >> 4;
    v->env_decay_sub = data & 0x0F;
    if (v->env_state == RL_SID_ENV_ATTACK) {
        v->env_counter_compare = v->env_attack_add;
    } else if (v->env_state == RL_SID_ENV_DECAY) {
        v->env_counter_compare = v->env_decay_sub;
    }
}

static void set_susrel(rl_sid_voice *v, uint8_t data)
{
    v->env_sustain_level = (uint32_t)(data >> 4) * 0x11;
    v->env_release_sub = data & 0x0F;
    if (v->env_state == RL_SID_ENV_RELEASE) {
        v->env_counter_compare = v->env_release_sub;
    }
}

static void set_ctrl(rl_sid_voice *v, uint8_t data)
{
    if ((data & RL_SID_CTRL_TEST) && !(v->ctrl & RL_SID_CTRL_TEST)) {
        v->wav_accum = 0;
        uint32_t bit19 = (v->noise_shift >> 19) & 1;
        v->noise_shift = (v->noise_shift & 0x007FFFFD) | ((bit19 ^ 1) << 1);
    } else if (!(data & RL_SID_CTRL_TEST) && (v->ctrl & RL_SID_CTRL_TEST)) {
        uint32_t bit0 = ((v->noise_shift >> 22) ^ (v->noise_shift >> 17)) & 0x01;
        v->noise_shift <<= 1;
        v->noise_shift &= 0x007FFFFF;
        v->noise_shift |= bit0;
    }

    if ((data & RL_SID_CTRL_GATE) && !(v->ctrl & RL_SID_CTRL_GATE)) {
        v->env_state = RL_SID_ENV_ATTACK;
        v->env_counter_compare = v->env_attack_add;
    } else if (!(data & RL_SID_CTRL_GATE) && (v->ctrl & RL_SID_CTRL_GATE)) {
        v->env_state = RL_SID_ENV_RELEASE;
        v->env_counter_compare = v->env_release_sub;
    }

    if ((data & 0xF0) > 0x80) {
        v->noise_shift &= 0x007FFFFF ^ (1 << 22) ^ (1 << 20) ^ (1 << 16) ^ (1 << 13) ^ (1 << 11) ^ (1 << 7) ^
                          (1 << 4) ^ (1 << 2);
    }

    v->ctrl = data;
}

static uint32_t wavnone(rl_sid_voice *v)
{
    if (v->wav_accum) {
        uint32_t sm = (v->wav_accum >> 12);
        v->wav_accum >>= 1;
        return sm;
    }
    return 0;
}

static uint32_t triangle(const rl_sid_voice *v, const rl_sid_voice *v_sync)
{
    const bool ring = 0 != (v->ctrl & RL_SID_CTRL_RINGMOD);
    uint32_t msb = (ring ? v->wav_accum ^ v_sync->wav_accum : v->wav_accum) & 0x00800000;
    return ((msb ? ~v->wav_accum : v->wav_accum) >> 11) & 0x0FFF;
}

static uint32_t sawtooth(const rl_sid_voice *v)
{
    return v->wav_accum >> 12;
}

static uint32_t pulse(const rl_sid_voice *v)
{
    if (v->ctrl & RL_SID_CTRL_TEST) {
        return 0x0FFF;
    }
    if ((v->wav_accum >> 12) >= v->pulse_width) {
        return 0x0FFF;
    }
    return 0x0000;
}

static uint32_t trisaw(const rl_sid_voice *v, const rl_sid_voice *v_sync)
{
    uint32_t sm = triangle(v, v_sync) & sawtooth(v);
    return (sm >> 1) & (sm << 1);
}

static uint32_t tripulse(const rl_sid_voice *v, const rl_sid_voice *v_sync)
{
    uint32_t sm = triangle(v, v_sync) & pulse(v);
    return (sm >> 1) & (sm << 1);
}

static uint32_t sawpulse(const rl_sid_voice *v)
{
    uint32_t sm = sawtooth(v) & pulse(v);
    return (sm >> 1) & (sm << 1);
}

static uint32_t trisawpulse(const rl_sid_voice *v, const rl_sid_voice *v_sync)
{
    uint32_t sm = triangle(v, v_sync) & sawtooth(v) & pulse(v);
    return (sm >> 1) && (sm << 1);
}

static uint32_t noise(const rl_sid_voice *v)
{
    uint32_t s = v->noise_shift;
    return (SID_BIT(s, 22) << 11) | (SID_BIT(s, 20) << 10) | (SID_BIT(s, 16) << 9) | (SID_BIT(s, 13) << 8) |
           (SID_BIT(s, 11) << 7) | (SID_BIT(s, 7) << 6) | (SID_BIT(s, 4) << 5) | (SID_BIT(s, 2) << 4);
}

static void voice_tick(rl_sid *s, int voice_index)
{
    rl_sid_voice *v = &s->voice[voice_index];

    if (0 == (v->ctrl & RL_SID_CTRL_TEST)) {
        uint32_t prev_accum = v->wav_accum;
        v->wav_accum = (v->wav_accum + v->freq) & 0x00FFFFFF;
        if ((v->wav_accum & 0x00080000) && !(prev_accum & 0x00080000)) {
            uint32_t n = v->noise_shift;
            uint32_t new_bit = ((n >> 22) ^ (n >> 17)) & 1;
            v->noise_shift = ((n << 1) | new_bit) & 0x007FFFFF;
        }
        v->sync = (v->wav_accum & 0x00800000) && !(prev_accum & 0x00800000);
    }
    const rl_sid_voice *v_sync = &s->voice[(voice_index + 2) % 3];
    uint32_t sm;
    switch ((v->ctrl >> 4) & 0x0F) {
    case 0:
        sm = wavnone(v);
        break;
    case 1:
        sm = triangle(v, v_sync);
        break;
    case 2:
        sm = sawtooth(v);
        break;
    case 3:
        sm = trisaw(v, v_sync);
        break;
    case 4:
        sm = pulse(v);
        break;
    case 5:
        sm = tripulse(v, v_sync);
        break;
    case 6:
        sm = sawpulse(v);
        break;
    case 7:
        sm = trisawpulse(v, v_sync);
        break;
    case 8:
        sm = noise(v);
        break;
    default:
        sm = 0;
        break;
    }
    v->wav_output = sm;

    uint32_t lfsr = v->env_counter;
    if (lfsr != rate_count_period[v->env_counter_compare & 0x0F]) {
        const uint32_t feedback = ((lfsr >> 14) ^ (lfsr >> 13)) & 1;
        lfsr = ((lfsr << 1) | feedback) & 0x7FFF;
        v->env_counter = lfsr;
    } else {
        v->env_counter = 0x7FFF;
        if ((v->env_state == RL_SID_ENV_ATTACK) ||
            (++v->env_exp_counter == env_gen_dr_divisors[v->env_cur_level & 0xFF])) {
            v->env_exp_counter = 0;
            switch (v->env_state) {
            case RL_SID_ENV_ATTACK:
                if (((++v->env_cur_level) & 0xFF) == 0xFF) {
                    v->env_state = RL_SID_ENV_DECAY;
                    v->env_counter_compare = v->env_decay_sub;
                }
                break;
            case RL_SID_ENV_DECAY:
                if (v->env_cur_level != v->env_sustain_level) {
                    v->env_cur_level = (v->env_cur_level - 1) & 0xFF;
                    if (0 == v->env_cur_level) {
                        v->env_state = RL_SID_ENV_FROZEN;
                    }
                }
                break;
            case RL_SID_ENV_RELEASE:
                v->env_cur_level = (v->env_cur_level - 1) & 0xFF;
                if (0 == v->env_cur_level) {
                    v->env_state = RL_SID_ENV_FROZEN;
                }
                break;
            case RL_SID_ENV_FROZEN:
                v->env_cur_level = 0;
                break;
            }
        }
    }
}

static void voice_sync(rl_sid *s, int voice_index)
{
    const rl_sid_voice *v = &s->voice[voice_index];
    rl_sid_voice *v_sync = &s->voice[(voice_index + 2) % 3];
    if (v->sync && (v_sync->ctrl & RL_SID_CTRL_SYNC)) {
        v_sync->wav_accum = 0;
    }
}

static int filter_output(rl_sid_filter *f, int vi)
{
    int w0_dt = f->w0 / (1 << 6);
    vi = vi / (1 << 7);

    int d_vlp = (w0_dt * f->v_bp) / (1 << 14);
    f->v_lp -= d_vlp;
    int d_vbp = (w0_dt * f->v_hp) / (1 << 14);
    f->v_bp -= d_vbp;
    f->v_hp = ((f->v_bp * f->resonance_coeff_div_1024) / (1 << 10)) - f->v_lp - vi;

    int vf = 0;
    if (f->mode & RL_SID_FILTER_LP) {
        vf += f->v_lp;
    }
    if (f->mode & RL_SID_FILTER_BP) {
        vf += f->v_bp;
    }
    if (f->mode & RL_SID_FILTER_HP) {
        vf += f->v_hp;
    }
    return vf * (1 << 7);
}

static void ring_push(rl_sid *s, float sample)
{
    if (s->ring_len == RL_SID_RING) {
        s->ring_head = (s->ring_head + 1) % RL_SID_RING;
        s->ring_len--;
        s->dropped++;
    }
    s->ring[(s->ring_head + s->ring_len) % RL_SID_RING] = sample;
    s->ring_len++;
}

static void tick(rl_sid *s)
{
    if (s->bus_decay > 0) {
        if (--s->bus_decay == 0) {
            s->bus_value = 0;
        }
    }

    for (int i = 0; i < 3; i++) {
        voice_tick(s, i);
    }
    for (int i = 0; i < 3; i++) {
        voice_sync(s, i);
    }
    int sum_filtered_outp = 0;
    int sum_outp = 0;
    for (int i = 0; i < 3; i++) {
        const rl_sid_voice *v = &s->voice[i];
        int wav_out = (int)v->wav_output;
        int env_out = (int)v->env_cur_level;
        if (s->filter.voices & (1 << i)) {
            sum_filtered_outp += wav_out * env_out;
        } else if (v->muted) {
            sum_outp += 0;
        } else {
            sum_outp += wav_out * env_out;
        }
    }
    int accu = (sum_outp + filter_output(&s->filter, sum_filtered_outp)) * s->filter.volume;
    int sample = accu / (1 << 12);
    s->sample_accum += ((float)sample / 16384.0f);
    s->sample_accum_count += 1.0f;

    s->sample_counter -= SID_FIXEDPOINT_SCALE;
    if (s->sample_counter <= 0) {
        s->sample_counter += s->sample_period;
        float mean = s->sample_accum / s->sample_accum_count;
        ring_push(s, s->sample_mag * mean);
        s->sample_accum = 0.0f;
        s->sample_accum_count = 0.0f;
    }
}

void rl_sid_run(rl_sid *s, uint64_t cycle)
{
    while (s->cycle < cycle) {
        tick(s);
        s->cycle++;
    }
}

void rl_sid_set_pot(rl_sid *s, uint8_t x, uint8_t y)
{
    s->pot_x = x;
    s->pot_y = y;
}

uint8_t rl_sid_peek(const rl_sid *s, unsigned reg)
{
    switch (reg & 0x1F) {
    case RL_SID_POT_X:
        return s->pot_x;
    case RL_SID_POT_Y:
        return s->pot_y;
    case RL_SID_OSC3:
        return (uint8_t)(s->voice[2].wav_output >> 4);
    case RL_SID_ENV3:
        return (uint8_t)s->voice[2].env_cur_level;
    default:
        return s->bus_value;
    }
}

uint8_t rl_sid_read(rl_sid *s, unsigned reg)
{
    uint8_t data = rl_sid_peek(s, reg);
    switch (reg & 0x1F) {
    case RL_SID_POT_X:
    case RL_SID_POT_Y:
    case RL_SID_OSC3:
    case RL_SID_ENV3:
        s->bus_value = 0;
        break;
    default:
        break;
    }
    return data;
}

void rl_sid_write(rl_sid *s, unsigned reg, uint8_t data)
{
    s->bus_value = data;
    s->bus_decay = 0x2000;
    switch (reg & 0x1F) {
    case RL_SID_V1_FREQ_LO:
        set_freq_lo(&s->voice[0], data);
        break;
    case RL_SID_V1_FREQ_HI:
        set_freq_hi(&s->voice[0], data);
        break;
    case RL_SID_V1_PW_LO:
        set_pw_lo(&s->voice[0], data);
        break;
    case RL_SID_V1_PW_HI:
        set_pw_hi(&s->voice[0], data);
        break;
    case RL_SID_V1_CTRL:
        set_ctrl(&s->voice[0], data);
        break;
    case RL_SID_V1_ATKDEC:
        set_atkdec(&s->voice[0], data);
        break;
    case RL_SID_V1_SUSREL:
        set_susrel(&s->voice[0], data);
        break;
    case RL_SID_V2_FREQ_LO:
        set_freq_lo(&s->voice[1], data);
        break;
    case RL_SID_V2_FREQ_HI:
        set_freq_hi(&s->voice[1], data);
        break;
    case RL_SID_V2_PW_LO:
        set_pw_lo(&s->voice[1], data);
        break;
    case RL_SID_V2_PW_HI:
        set_pw_hi(&s->voice[1], data);
        break;
    case RL_SID_V2_CTRL:
        set_ctrl(&s->voice[1], data);
        break;
    case RL_SID_V2_ATKDEC:
        set_atkdec(&s->voice[1], data);
        break;
    case RL_SID_V2_SUSREL:
        set_susrel(&s->voice[1], data);
        break;
    case RL_SID_V3_FREQ_LO:
        set_freq_lo(&s->voice[2], data);
        break;
    case RL_SID_V3_FREQ_HI:
        set_freq_hi(&s->voice[2], data);
        break;
    case RL_SID_V3_PW_LO:
        set_pw_lo(&s->voice[2], data);
        break;
    case RL_SID_V3_PW_HI:
        set_pw_hi(&s->voice[2], data);
        break;
    case RL_SID_V3_CTRL:
        set_ctrl(&s->voice[2], data);
        break;
    case RL_SID_V3_ATKDEC:
        set_atkdec(&s->voice[2], data);
        break;
    case RL_SID_V3_SUSREL:
        set_susrel(&s->voice[2], data);
        break;
    case RL_SID_FC_LO:
        if ((data ^ s->filter.cutoff) & 7) {
            s->filter.cutoff = (uint16_t)((s->filter.cutoff & 0x7F8) | (data & 7));
            set_filter_cutoff(&s->filter);
        }
        break;
    case RL_SID_FC_HI:
        s->filter.cutoff = (uint16_t)((data << 3) | (s->filter.cutoff & 7));
        set_filter_cutoff(&s->filter);
        break;
    case RL_SID_RES_FILT:
        s->filter.voices = data & 7;
        s->filter.resonance = data >> 4;
        set_resonance(&s->filter);
        break;
    case RL_SID_MODE_VOL:
        s->filter.volume = data & 0x0F;
        s->filter.mode = data >> 4;
        s->voice[2].muted = 0 != (s->filter.mode & RL_SID_FILTER_3OFF);
        break;
    default:
        break;
    }
}

size_t rl_sid_samples(rl_sid *s, float *out, size_t max)
{
    size_t n = s->ring_len < max ? s->ring_len : max;
    for (size_t i = 0; i < n; i++) {
        out[i] = s->ring[(s->ring_head + i) % RL_SID_RING];
    }
    s->ring_head = (s->ring_head + n) % RL_SID_RING;
    s->ring_len -= n;
    return n;
}
