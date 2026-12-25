/**
 * @file saa1099.c
 * @brief Philips SAA1099 sound generator, ported from SAASound's device
 * (SAADevice, SAAFreq, SAANoise, SAAEnv, SAAAmp).
 */
#include "saa1099.h"

#include <string.h>

#define THRESHOLD 128000000u
#define NOISE_ADD 128000000u

static const uint8_t ENV_PHASES[8] = {1, 1, 1, 1, 2, 2, 1, 1};
static const bool ENV_LOOP[8] = {false, true, false, true, false, true, false, true};

static const uint8_t PDM[8][16] = {
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8},
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},
    {0, 2, 3, 5, 6, 8, 9, 11, 12, 14, 15, 17, 18, 20, 21, 23},
    {0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30},
    {0, 3, 5, 8, 10, 13, 15, 18, 20, 23, 25, 28, 30, 33, 35, 38},
    {0, 3, 6, 9, 12, 15, 18, 21, 24, 27, 30, 33, 36, 39, 42, 45},
    {0, 4, 7, 11, 14, 18, 21, 25, 28, 32, 35, 39, 42, 46, 49, 53},
};

static int env_shape(unsigned mode, unsigned phase, unsigned pos)
{
    int up = (int)pos, down = 15 - (int)pos;
    switch (mode) {
    case 0:
        return 0;
    case 1:
        return 15;
    case 2:
    case 3:
        return phase == 0 ? down : 0;
    case 4:
    case 5:
        return phase == 0 ? up : down;
    default:
        return phase == 0 ? up : 0;
    }
}

static int env_level(const rl_saa1099_env *e)
{
    int v = env_shape(e->mode, e->phase, e->position);
    if (e->resolution == 2)
        v &= ~1;
    return v;
}

static void env_set_levels(rl_saa1099_env *e)
{
    int top = e->resolution == 2 ? 14 : 15;
    if (e->ended && !e->looping)
        e->left = 0;
    else
        e->left = env_level(e);
    e->right = e->invert_right ? top - e->left : e->left;
}

static void env_set_new_data(rl_saa1099_env *e, uint8_t data)
{
    e->phase = 0;
    e->position = 0;
    e->mode = (data >> 1) & 7u;
    e->invert_right = data & 1u;
    e->external = (data & 0x20u) != 0;
    e->phases = ENV_PHASES[e->mode];
    e->looping = ENV_LOOP[e->mode];
    e->resolution = (data & 0x10u) ? 2 : 1;
    e->enabled = (data & 0x80u) != 0;
    if (e->enabled) {
        e->ended = false;
    } else {
        e->ended = true;
        e->phase = 0;
        e->position = 0;
    }
    env_set_levels(e);
}

static void env_control(rl_saa1099_env *e, uint8_t data)
{
    bool enabled = (data & 0x80u) != 0;
    if (!enabled && !e->enabled)
        return;
    e->enabled = enabled;
    if (!enabled) {
        e->ended = true;
        return;
    }
    uint8_t res = (data & 0x10u) ? 2 : 1;
    if (e->resolution == 1 && res == 2)
        e->position &= 0x0Eu;
    else if (e->resolution == 2 && res == 1)
        e->position |= 0x01u;
    e->resolution = res;
    if (e->ended) {
        env_set_new_data(e, data);
        e->new_data = false;
    } else {
        env_set_levels(e);
        e->new_data = true;
        e->next_data = data;
    }
}

static void env_tick(rl_saa1099_env *e)
{
    if (!e->enabled) {
        e->ended = true;
        e->phase = 0;
        e->position = 0;
        return;
    }
    if (e->ended)
        return;
    e->position = (uint8_t)(e->position + e->resolution);
    bool process = false;
    if (e->position >= 16) {
        e->phase++;
        if (e->phase == e->phases) {
            if (!e->looping) {
                e->ended = true;
                process = true;
            } else {
                e->ended = false;
                e->phase = 0;
                e->position = (uint8_t)(e->position - 16);
                process = true;
            }
        } else {
            e->ended = false;
            e->position = (uint8_t)(e->position - 16);
        }
    } else {
        e->ended = false;
    }
    if (e->new_data && process) {
        e->new_data = false;
        env_set_new_data(e, e->next_data);
    } else {
        env_set_levels(e);
    }
}

static void noise_shift(rl_saa1099_noise *n)
{
    if (n->rand & 1u)
        n->rand = (n->rand >> 1) ^ 0x20400u;
    else
        n->rand >>= 1;
}

static void noise_tick(rl_saa1099_noise *n)
{
    if (n->sync || n->source == 3)
        return;
    n->counter += n->add;
    while (n->counter >= THRESHOLD) {
        n->counter -= THRESHOLD;
        noise_shift(n);
    }
}

static uint64_t freq_add(unsigned octave, unsigned offset)
{
    return ((uint64_t)THRESHOLD << octave) / (511u - offset);
}

static void freq_set_add(rl_saa1099_freq *f)
{
    f->add = freq_add(f->cur_octave, f->cur_offset);
}

static void freq_update(rl_saa1099_freq *f)
{
    if (!f->new_data)
        return;
    f->cur_octave = f->next_octave;
    if (!f->ignore_offset) {
        f->cur_offset = f->next_offset;
        f->new_data = false;
    }
    f->ignore_offset = false;
    freq_set_add(f);
}

static void freq_offset(rl_saa1099_freq *f, uint8_t v)
{
    if (!f->sync) {
        f->next_offset = v;
        f->new_data = true;
        if (f->next_octave == f->cur_octave)
            f->ignore_offset = true;
    } else {
        f->new_data = false;
        f->ignore_offset = false;
        f->cur_offset = v;
        f->next_offset = v;
        f->cur_octave = f->next_octave;
        freq_set_add(f);
    }
}

static void freq_octave(rl_saa1099_freq *f, uint8_t v)
{
    if (!f->sync) {
        f->next_octave = v;
        f->new_data = true;
        f->ignore_offset = false;
    } else {
        f->new_data = false;
        f->ignore_offset = false;
        f->cur_octave = v;
        f->next_octave = v;
        f->cur_offset = f->next_offset;
        freq_set_add(f);
    }
}

static int freq_tick(rl_saa1099 *s, unsigned ch)
{
    rl_saa1099_freq *f = &s->freq[ch];
    if (f->sync)
        return 1;
    f->counter += f->add;
    while (f->counter >= THRESHOLD) {
        f->counter -= THRESHOLD;
        f->level = 1 - f->level;
        if (ch == 1 || ch == 4) {
            rl_saa1099_env *e = &s->env[ch / 3u];
            if (e->enabled && !e->external)
                env_tick(e);
        } else if (ch == 0 || ch == 3) {
            rl_saa1099_noise *n = &s->noise[ch / 3u];
            if (n->source == 3)
                noise_shift(n);
        }
        freq_update(f);
    }
    return f->level;
}

static void amp_out(rl_saa1099 *s, unsigned ch, unsigned *l, unsigned *r)
{
    rl_saa1099_amp *a = &s->amp[ch];
    if (a->sync) {
        *l = *r = 0;
        return;
    }
    int level = freq_tick(s, ch);
    int noise = (int)(s->noise[ch / 3u].rand & 1u);
    switch (a->mix) {
    case 0:
        a->intermediate = 0;
        break;
    case 1:
        a->intermediate = level * 2;
        break;
    case 2:
        a->intermediate = noise * 2;
        break;
    default:
        a->intermediate = level * (2 - noise);
        break;
    }
    const rl_saa1099_env *e = &s->env[ch / 3u];
    if (a->mute) {
        *l = *r = 0;
    } else if ((ch == 2 || ch == 5) && e->enabled) {
        *l = PDM[a->left >> 1][e->left] * 4u * (unsigned)(2 - a->intermediate);
        *r = PDM[a->right >> 1][e->right] * 4u * (unsigned)(2 - a->intermediate);
    } else {
        *l = a->left * (unsigned)a->intermediate * 16u;
        *r = a->right * (unsigned)a->intermediate * 16u;
    }
}

uint32_t rl_saa1099_tone_period(const rl_saa1099 *s, unsigned ch)
{
    const rl_saa1099_freq *f = &s->freq[ch];
    return (511u - f->cur_offset) << (8u - f->cur_octave);
}

void rl_saa1099_reset(rl_saa1099 *s)
{
    memset(s, 0, sizeof *s);
    for (unsigned i = 0; i < 6; i++) {
        s->freq[i].level = 1;
        freq_set_add(&s->freq[i]);
        s->amp[i].mute = true;
    }
    for (unsigned i = 0; i < 2; i++) {
        s->noise[i].rand = 0xFFFFFFFFu;
        s->noise[i].add = NOISE_ADD;
        s->env[i].ended = true;
        s->env[i].resolution = 1;
    }
}

void rl_saa1099_control_w(rl_saa1099 *s, uint8_t data)
{
    s->selected_reg = data & 0x1Fu;
    if (s->selected_reg == 24 || s->selected_reg == 25) {
        rl_saa1099_env *e = &s->env[s->selected_reg - 24u];
        if (e->external && e->enabled)
            env_tick(e);
    }
}

void rl_saa1099_data_w(rl_saa1099 *s, uint8_t data)
{
    unsigned reg = s->selected_reg;
    switch (reg) {
    case 0:
    case 1:
    case 2:
    case 3:
    case 4:
    case 5:
        s->amp[reg].left = data & 0x0Fu;
        s->amp[reg].right = (data >> 4) & 0x0Fu;
        break;
    case 8:
    case 9:
    case 10:
    case 11:
    case 12:
    case 13:
        freq_offset(&s->freq[reg - 8u], data);
        break;
    case 16:
    case 17:
    case 18:
        freq_octave(&s->freq[(reg - 16u) * 2u], data & 7u);
        freq_octave(&s->freq[(reg - 16u) * 2u + 1u], (data >> 4) & 7u);
        break;
    case 20:
        for (unsigned ch = 0; ch < 6; ch++)
            s->amp[ch].mix = (uint8_t)((s->amp[ch].mix & 2u) | ((data >> ch) & 1u));
        break;
    case 21:
        for (unsigned ch = 0; ch < 6; ch++)
            s->amp[ch].mix = (uint8_t)((s->amp[ch].mix & 1u) | (((data >> ch) & 1u) << 1));
        break;
    case 22:
        for (unsigned i = 0; i < 2; i++) {
            s->noise[i].source = (data >> (4u * i)) & 3u;
            s->noise[i].add = NOISE_ADD >> s->noise[i].source;
        }
        break;
    case 24:
    case 25:
        env_control(&s->env[reg - 24u], data);
        break;
    case 28: {
        bool sync = (data & 2u) != 0;
        if (sync != s->sync) {
            for (unsigned ch = 0; ch < 6; ch++) {
                rl_saa1099_freq *f = &s->freq[ch];
                f->sync = sync;
                if (sync) {
                    f->counter = 0;
                    f->level = 1;
                    f->cur_octave = f->next_octave;
                    f->cur_offset = f->next_offset;
                    freq_set_add(f);
                }
                s->amp[ch].sync = sync;
            }
            for (unsigned i = 0; i < 2; i++) {
                if (sync)
                    s->noise[i].counter = 0;
                s->noise[i].sync = sync;
            }
            s->sync = sync;
        }
        bool en = (data & 1u) != 0;
        if (en != s->output_enabled) {
            for (unsigned ch = 0; ch < 6; ch++)
                s->amp[ch].mute = !en;
            s->output_enabled = en;
        }
        break;
    }
    default:
        break;
    }
}

void rl_saa1099_generate(rl_saa1099 *s, int16_t *out, size_t frames)
{
    for (size_t j = 0; j < frames; j++) {
        noise_tick(&s->noise[0]);
        noise_tick(&s->noise[1]);
        unsigned sl = 0, sr = 0;
        for (unsigned ch = 0; ch < 6; ch++) {
            unsigned l, r;
            amp_out(s, ch, &l, &r);
            sl += l;
            sr += r;
        }
        out[2 * j] = (int16_t)(sl * RL_SAA1099_OUT_SCALE);
        out[2 * j + 1] = (int16_t)(sr * RL_SAA1099_OUT_SCALE);
    }
}
