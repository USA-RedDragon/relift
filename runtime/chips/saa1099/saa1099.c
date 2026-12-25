/**
 * @file saa1099.c
 * @brief Philips SAA1099 sound generator, ported from MAME's saa1099.cpp.
 */
#include "saa1099.h"

#include <string.h>

#define LEFT 0
#define RIGHT 1

static const uint16_t AMPLITUDE[16] = {
    0 * 32767 / 16,  1 * 32767 / 16,  2 * 32767 / 16,  3 * 32767 / 16, 4 * 32767 / 16,  5 * 32767 / 16,
    6 * 32767 / 16,  7 * 32767 / 16,  8 * 32767 / 16,  9 * 32767 / 16, 10 * 32767 / 16, 11 * 32767 / 16,
    12 * 32767 / 16, 13 * 32767 / 16, 14 * 32767 / 16, 15 * 32767 / 16,
};

static uint8_t envelope_value(unsigned mode, unsigned step)
{
    unsigned phase = step & 15u, quarter = step >> 4;
    unsigned down = 15u - phase, up = phase;
    switch (mode) {
    case 0:
        return 0;
    case 1:
        return 15;
    case 2:
        return quarter == 0 ? (uint8_t)down : 0;
    case 3:
        return (uint8_t)down;
    case 4:
        return quarter == 0 ? (uint8_t)up : quarter == 1 ? (uint8_t)down : 0;
    case 5:
        return (quarter & 1u) ? (uint8_t)down : (uint8_t)up;
    case 6:
        return quarter == 0 ? (uint8_t)up : 0;
    default:
        return (uint8_t)up;
    }
}

uint32_t rl_saa1099_tone_period(const rl_saa1099 *s, unsigned ch)
{
    const rl_saa1099_channel *c = &s->channels[ch];
    return (511u - c->frequency) << (8u - c->octave);
}

void rl_saa1099_reset(rl_saa1099 *s)
{
    memset(s, 0, sizeof *s);
    s->noise[0].level = 0xFFFFFFFFu;
    s->noise[1].level = 0xFFFFFFFFu;
}

static void envelope_w(rl_saa1099 *s, unsigned ch)
{
    rl_saa1099_channel *c = &s->channels[ch * 3u];
    if (s->env_enable[ch]) {
        unsigned mode = s->env_mode[ch];
        unsigned step = ((s->env_step[ch] + 1u) & 0x3Fu) | (s->env_step[ch] & 0x20u);
        s->env_step[ch] = (uint8_t)step;
        unsigned mask = s->env_bits[ch] ? 14u : 15u;
        uint8_t v = envelope_value(mode, step);
        uint8_t l = (uint8_t)(v & mask);
        uint8_t r = s->env_reverse_right[ch] ? (uint8_t)((15u - v) & mask) : l;
        for (unsigned i = 0; i < 3; i++) {
            c[i].envelope[LEFT] = l;
            c[i].envelope[RIGHT] = r;
        }
    } else {
        for (unsigned i = 0; i < 3; i++) {
            c[i].envelope[LEFT] = 16;
            c[i].envelope[RIGHT] = 16;
        }
    }
}

void rl_saa1099_control_w(rl_saa1099 *s, uint8_t data)
{
    s->selected_reg = data & 0x1Fu;
    if (s->selected_reg == 0x18 || s->selected_reg == 0x19) {
        if (s->env_clock[0])
            envelope_w(s, 0);
        if (s->env_clock[1])
            envelope_w(s, 1);
    }
}

void rl_saa1099_data_w(rl_saa1099 *s, uint8_t data)
{
    unsigned reg = s->selected_reg, ch;
    switch (reg) {
    case 0x00:
    case 0x01:
    case 0x02:
    case 0x03:
    case 0x04:
    case 0x05:
        ch = reg & 7u;
        s->channels[ch].amplitude[LEFT] = AMPLITUDE[data & 0x0Fu];
        s->channels[ch].amplitude[RIGHT] = AMPLITUDE[(data >> 4) & 0x0Fu];
        break;
    case 0x08:
    case 0x09:
    case 0x0A:
    case 0x0B:
    case 0x0C:
    case 0x0D:
        s->channels[reg & 7u].frequency = data;
        break;
    case 0x10:
    case 0x11:
    case 0x12:
        ch = (reg - 0x10u) << 1;
        s->channels[ch].octave = data & 7u;
        s->channels[ch + 1].octave = (data >> 4) & 7u;
        break;
    case 0x14:
        for (ch = 0; ch < 6; ch++)
            s->channels[ch].freq_enable = (data >> ch) & 1u;
        break;
    case 0x15:
        for (ch = 0; ch < 6; ch++)
            s->channels[ch].noise_enable = (data >> ch) & 1u;
        break;
    case 0x16:
        s->noise_params[0] = data & 3u;
        s->noise_params[1] = (data >> 4) & 3u;
        break;
    case 0x18:
    case 0x19:
        ch = reg - 0x18u;
        s->env_reverse_right[ch] = data & 1u;
        s->env_mode[ch] = (data >> 1) & 7u;
        s->env_bits[ch] = (data >> 4) & 1u;
        s->env_clock[ch] = (data >> 5) & 1u;
        s->env_enable[ch] = (data >> 7) & 1u;
        s->env_step[ch] = 0;
        break;
    case 0x1C:
        s->all_ch_enable = data & 1u;
        s->sync_state = (data >> 1) & 1u;
        if (data & 2u) {
            for (ch = 0; ch < 6; ch++) {
                s->channels[ch].level = 0;
                s->channels[ch].counter = (int32_t)rl_saa1099_tone_period(s, ch);
            }
        }
        break;
    default:
        break;
    }
}

void rl_saa1099_generate(rl_saa1099 *s, int16_t *out, size_t frames)
{
    if (!s->all_ch_enable) {
        memset(out, 0, frames * 2 * sizeof *out);
        return;
    }
    for (unsigned ch = 0; ch < 2; ch++) {
        if (s->noise_params[ch] < 3)
            s->noise[ch].freq = 256 << s->noise_params[ch];
        else
            s->noise[ch].freq = (int32_t)rl_saa1099_tone_period(s, ch * 3u);
    }
    for (size_t j = 0; j < frames; j++) {
        int32_t out_l = 0, out_r = 0;
        for (unsigned ch = 0; ch < 6; ch++) {
            rl_saa1099_channel *c = &s->channels[ch];
            while (c->counter <= 0) {
                c->counter += (int32_t)rl_saa1099_tone_period(s, ch);
                c->level ^= 1u;
                if (ch == 1 && !s->env_clock[0])
                    envelope_w(s, 0);
                if (ch == 4 && !s->env_clock[1])
                    envelope_w(s, 1);
            }
            c->counter -= RL_SAA1099_CLOCK_DIVIDER;
            unsigned level = 0;
            unsigned noise_out = s->noise[ch / 3u].level & 1u;
            unsigned tone_out = c->level & 1u;
            if (c->noise_enable) {
                if (c->freq_enable)
                    level = noise_out ? tone_out << 1 : tone_out;
                else
                    level = noise_out;
            } else if (c->freq_enable) {
                level = tone_out;
            }
            if (level > 0) {
                out_l += (int32_t)c->amplitude[LEFT] * c->envelope[LEFT] / 16 / (int32_t)level;
                out_r += (int32_t)c->amplitude[RIGHT] * c->envelope[RIGHT] / 16 / (int32_t)level;
            }
        }
        for (unsigned ch = 0; ch < 2; ch++) {
            rl_saa1099_noise *n = &s->noise[ch];
            while (n->counter <= 0) {
                n->counter += n->freq;
                if (((n->level & 0x20000u) == 0) != ((n->level & 0x0400u) == 0))
                    n->level = (n->level << 1) | 1u;
                else
                    n->level <<= 1;
            }
            n->counter -= RL_SAA1099_CLOCK_DIVIDER;
        }
        out[2 * j] = (int16_t)(out_l / 6);
        out[2 * j + 1] = (int16_t)(out_r / 6);
    }
}
