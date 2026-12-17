/* SPU voice synthesis and stereo mix, one sample frame at a time. */
#include "ps1_int.h"
#include "spu_gaussian.h"

enum { ATTACK, DECAY, SUSTAIN, RELEASE, OFF };

/* Register indices within one voice, in halfwords. */
enum { LEFT, RIGHT, PITCH, START, ADSR1, ADSR2, ENVX, LOOP };

typedef struct voice_mix {
    int32_t dry[2];
    int32_t wet[2];
    int32_t capture[4];
} voice_mix;

static int16_t clip(int64_t x)
{
    if (x < INT16_MIN)
        return INT16_MIN;
    if (x > INT16_MAX)
        return INT16_MAX;
    return (int16_t)x;
}

static int32_t signed_word(uint16_t x)
{
    return (x ^ 0x8000) - 0x8000;
}

/* Keep the extra positive bit when two negative full-scale values meet. */
static int32_t scale(int32_t x, int32_t gain)
{
    return (int32_t)(((int64_t)x * gain) >> 15);
}

static uint32_t mask_pair(const ps1_spu *s, unsigned offset)
{
    return s->regs[offset / 2] | ((uint32_t)s->regs[offset / 2 + 1] << 16);
}

void ps1_spu_key(ps1_spu *s, uint32_t off, uint16_t value)
{
    switch (off) {
    case 0x188: s->kon_pending |= value; break;
    case 0x18a: s->kon_pending |= (value & 255u) << 16; break;
    case 0x18c: s->koff_pending |= value; break;
    case 0x18e: s->koff_pending |= (value & 255u) << 16; break;
    }
}

static void clock_noise(ps1_spu *s, uint16_t control)
{
    unsigned shift = (control >> 10) & 15;
    s->noise_div += 1u << (shift == 15 ? 15 : shift + 1);
    if (!(s->noise_div & 0x8000))
        return;
    s->noise_div = 0;
    s->noise_cnt += shift == 15 ? 8 : 4 + ((control >> 8) & 3);
    if (s->noise_cnt & 8) {
        s->noise_cnt &= 7;
        unsigned bits = s->noise_level;
        unsigned feedback = 1 ^ (bits >> 15) ^ (bits >> 12) ^ (bits >> 11) ^ (bits >> 10);
        s->noise_level = (uint16_t)((bits << 1) | (feedback & 1));
    }
}

/* A rate trades step size for time between steps. Inversion changes the
 * step itself, not the level used for exponential scaling. */
static int32_t tick_gain(ps1_env *timer, int32_t level, unsigned rate,
                         bool down, bool invert, bool exponential)
{
    if (rate == 127)
        return level;
    unsigned shift = rate >> 2;
    int step = rate & 3;
    int delta = down != invert ? step - 8 : 7 - step;
    uint32_t increment = 1u << (shift <= 11 ? 15 : shift < 26 ? 26 - shift : 0);
    if (shift < 11)
        delta *= 1 << (11 - shift);

    if (exponential && down) {
        delta = scale(delta, level);
    } else if (exponential && (level & 0x6000) == 0x6000) {
        /* This bit test also selects small negative levels. */
        unsigned slow_clock = shift < 10 ? 0 : shift == 10 ? 1 : 2;
        delta >>= 2 - slow_clock;
        increment >>= slow_clock;
        if (!increment)
            increment = 1;
    }

    timer->counter += increment;
    if (!(timer->counter & 0x8000))
        return level;
    timer->counter = 0; /* No fractional carry to the next step. */
    level = clip((int64_t)level + delta);
    if (down && (invert ? level > 0 : level < 0))
        return 0;
    return level;
}

static void tick_adsr(ps1_voice *v, uint16_t a, uint16_t b)
{
    /* Only attack tests its transition before the rate is selected. */
    if (v->phase == ATTACK && v->env == INT16_MAX)
        v->phase = DECAY;
    switch (v->phase) {
    case ATTACK:
        v->env = tick_gain(&v->adsr, v->env, (a >> 8) & 127, false, false, a & 0x8000);
        break;
    case DECAY:
        v->env = tick_gain(&v->adsr, v->env, ((a >> 4) & 15) * 4, true, false, true);
        if (v->env < 2048 * (1 + (a & 15)))
            v->phase = SUSTAIN;
        break;
    case SUSTAIN:
        v->env = tick_gain(&v->adsr, v->env, (b >> 6) & 127, b & 0x4000, false, b & 0x8000);
        break;
    case RELEASE:
        if ((b & 31) != 31)
            v->env = tick_gain(&v->adsr, v->env, (b & 31) * 4, true, false, b & 32);
        if (!v->env)
            v->phase = OFF;
        break;
    }
}

static void volumes(int32_t level[2], ps1_env timer[2], const uint16_t *control, uint16_t *current)
{
    for (unsigned side = 0; side < 2; ++side) {
        uint16_t word = control[side];
        if (word & 0x8000)
            level[side] = tick_gain(&timer[side], level[side], word & 127,
                                    word & 0x2000, word & 0x1000, word & 0x4000);
        else
            level[side] = signed_word((uint16_t)(2 * word));
        current[side] = (uint16_t)level[side];
    }
}

static void decode_four(ps1_voice *v, uint16_t data)
{
    static const int8_t predictor[16][2] = {
        {0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}
    };
    const int8_t *coeff = predictor[v->weight & 15];
    for (unsigned j = 0; j < 4; ++j, data >>= 4) {
        int digit = ((data & 15) ^ 8) - 8;
        int residual = v->shift <= 12 ? (digit * 4096) >> v->shift : digit < 0 ? -128 : 0;
        /* Round the two predictor terms independently, unlike interpolation. */
        int64_t sample = residual + (((int64_t)v->old * coeff[0]) >> 6)
                                  + (((int64_t)v->older * coeff[1]) >> 6);
        v->older = v->old;
        v->old = clip(sample);
        v->ring[v->wpos & 31] = (int16_t)v->old;
        v->wpos = (v->wpos + 1) & 31;
    }
    v->avail += 4;
}

static void refill(rl_ps1 *m, ps1_voice *v, uint16_t *reg, uint32_t bit, bool noise)
{
    ps1_spu *s = &m->spu;
    const uint32_t ram_mask = RL_PS1_SPU_RAM - 1;
    bool fetch = v->avail <= 10;
    bool header = fetch && !(v->addr & 15);
    if (header && (v->flags & 1)) {
        /* End belongs to the block just finished. Even a non-repeating
         * block redirects, without flushing pending samples or history. */
        s->endx |= bit;
        v->addr = v->loop & ram_mask & ~15u;
        if (!(v->flags & 2) && !noise) {
            v->env = 0;
            v->phase = RELEASE;
        }
    }

    /* While idle the comparator sees the previous halfword in sound RAM. */
    uint32_t address = fetch ? v->addr : (v->addr - 2u) & ram_mask;
    uint32_t irq = 8u * s->regs[0x1a4 / 2];
    if (irq == address || irq == (address & ~15u))
        ps1_spu_irq(m);
    if (!fetch)
        return;

    address &= ram_mask;
    if (header) {
        v->shift = s->ram[address] & 15;
        v->weight = s->ram[address] >> 4;
        v->flags = s->ram[address + 1];
        if ((v->flags & 4) && !v->loop_written) {
            v->loop = address;
            reg[LOOP] = (uint16_t)(address / 8);
        }
        address += 2;
    }
    uint16_t data = s->ram[address] | (s->ram[(address + 1) & ram_mask] << 8);
    v->addr = (address + 2) & ram_mask;
    decode_four(v, data);
}

static int32_t interpolate(const ps1_voice *v)
{
    unsigned i = (v->counter >> 4) & 255;
    unsigned p = v->rpos;
    int64_t sum = (int64_t)v->ring[p & 31] * gaussian[255 - i]
                + v->ring[(p + 1) & 31] * gaussian[511 - i]
                + v->ring[(p + 2) & 31] * gaussian[256 + i]
                + v->ring[(p + 3) & 31] * gaussian[i];
    return (int32_t)(sum >> 15);
}

static void advance(ps1_voice *v, const uint16_t *reg, bool modulate, int32_t previous)
{
    if (v->hold) {
        --v->hold;
        return;
    }
    uint32_t pitch = reg[PITCH];
    /* Modulation uses signed pitch, then wraps before the unsigned limit. */
    if (modulate)
        pitch = (uint16_t)scale(signed_word(reg[PITCH]), 32768 + previous);
    v->counter += pitch > 0x3fff ? 0x3fff : pitch;
    uint32_t consumed = v->counter >> 12;
    v->counter &= 0xfff;
    v->rpos = (v->rpos + consumed) & 31;
    v->avail -= (int32_t)consumed;
    tick_adsr(v, reg[ADSR1], reg[ADSR2]);
}

static void restart(ps1_voice *v, uint16_t start)
{
    /* Reset the cursors, not the ring contents or the latched loop point. */
    v->addr = (8u * start) & ~15u;
    v->phase = ATTACK;
    v->hold = 4;
    v->env = 0;
    v->adsr.counter = 0;
    v->counter = 0;
    v->old = v->older = 0;
    v->flags = 0;
    v->rpos = v->wpos = 0;
    v->avail = 0;
    v->loop_written = false;
}

static void capture_frame(rl_ps1 *m, const int32_t samples[4])
{
    ps1_spu *s = &m->spu;
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t address = i * 0x400 + 2 * (s->capture_pos & 511);
        uint16_t word = (uint16_t)samples[i];
        s->ram[address] = (uint8_t)word;
        s->ram[address + 1] = (uint8_t)(word >> 8);
        if (s->regs[0x1ac / 2] & 12)
            ps1_spu_touch(m, address);
    }
    s->capture_pos = (s->capture_pos + 1) & 511;
}

static void finish_mix(rl_ps1 *m, voice_mix *mix, uint16_t control)
{
    ps1_spu *s = &m->spu;
    if (!(control & 0x4000)) {
        mix->dry[0] = mix->dry[1] = 0;
        mix->wet[0] = mix->wet[1] = 0;
    }
    ps1_cdaudio_pop(m, &mix->capture[0], &mix->capture[1]);
    if (control & 1) {
        for (unsigned side = 0; side < 2; ++side) {
            int32_t cd = scale(mix->capture[side], signed_word(s->regs[0x1b0 / 2 + side]));
            mix->dry[side] += cd;
            if (control & 4)
                mix->wet[side] += cd;
        }
    }
    capture_frame(m, mix->capture);

    int32_t effect[2];
    int16_t output[2];
    ps1_spu_reverb_step(m, mix->wet[0], mix->wet[1], &effect[0], &effect[1]);
    for (unsigned side = 0; side < 2; ++side) {
        /* Dry clips separately before the return; the send never clips. */
        int16_t combined = clip(clip(mix->dry[side]) + (int64_t)effect[side]);
        output[side] = clip(scale(combined, s->main_vol[side]));
    }
    ps1_spu_output(s, output[0], output[1]);
}

void ps1_spu_voices_step(rl_ps1 *m)
{
    ps1_spu *s = &m->spu;
    uint32_t on = s->kon_pending, off = s->koff_pending;
    s->kon_pending = s->koff_pending = 0;
    uint16_t control = s->regs[0x1aa / 2];
    uint32_t modulation = mask_pair(s, 0x190);
    uint32_t noise = mask_pair(s, 0x194);
    uint32_t send = mask_pair(s, 0x198);
    clock_noise(s, control);

    voice_mix mix = {0};
    int32_t previous = 0;
    for (unsigned n = 0; n < 24; ++n) {
        ps1_voice *v = &s->voice[n];
        uint16_t *reg = &s->regs[8 * n];
        uint32_t bit = 1u << n;
        refill(m, v, reg, bit, noise & bit);
        int32_t source = (noise & bit) ? signed_word(s->noise_level) : interpolate(v);
        int32_t mono = scale(source, v->env);
        if (n == 1 || n == 3)
            mix.capture[2 + n / 2] = mono;
        for (unsigned side = 0; side < 2; ++side) {
            int32_t sample = scale(mono, v->vol[side]);
            mix.dry[side] += sample;
            if (send & bit)
                mix.wet[side] += sample;
        }
        advance(v, reg, n != 0 && (modulation & bit), previous);
        previous = mono;
        volumes(v->vol, v->vol_env, reg, &s->regs[0x200 / 2 + 2 * n]);

        /* Keys affect the next sample. Restart wins a simultaneous release. */
        if ((off & bit) && v->phase != OFF) {
            v->phase = RELEASE;
            v->adsr.counter = 0;
        }
        if (on & bit) {
            s->endx &= ~bit;
            restart(v, reg[START]);
        }
        if (!(control & 0x8000)) {
            v->phase = RELEASE;
            v->env = 0;
        }
        reg[ENVX] = (uint16_t)v->env;
    }
    s->regs[0x19c / 2] = (uint16_t)s->endx;
    s->regs[0x19e / 2] = (uint16_t)(s->endx >> 16);
    /* Unlike voice gains, the new main gains apply immediately. */
    volumes(s->main_vol, s->main_env, &s->regs[0x180 / 2], &s->regs[0x1b8 / 2]);
    finish_mix(m, &mix, control);
}
