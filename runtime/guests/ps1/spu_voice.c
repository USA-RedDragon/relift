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

/* coverage: ps1/modes spu.noise */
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

/* coverage: ps1/registers 0x1F801C08 0x1F801C0A 0x1F801C18 0x1F801C1A 0x1F801C28 0x1F801C2A */
/* coverage: ps1/registers 0x1F801C38 0x1F801C3A 0x1F801C48 0x1F801C4A 0x1F801C58 0x1F801C5A */
/* coverage: ps1/registers 0x1F801C68 0x1F801C6A 0x1F801C78 0x1F801C7A 0x1F801C88 0x1F801C8A */
/* coverage: ps1/registers 0x1F801C98 0x1F801C9A 0x1F801CA8 0x1F801CAA 0x1F801CB8 0x1F801CBA */
/* coverage: ps1/registers 0x1F801CC8 0x1F801CCA 0x1F801CD8 0x1F801CDA 0x1F801CE8 0x1F801CEA */
/* coverage: ps1/registers 0x1F801CF8 0x1F801CFA 0x1F801D08 0x1F801D0A 0x1F801D18 0x1F801D1A */
/* coverage: ps1/registers 0x1F801D28 0x1F801D2A 0x1F801D38 0x1F801D3A 0x1F801D48 0x1F801D4A */
/* coverage: ps1/registers 0x1F801D58 0x1F801D5A 0x1F801D68 0x1F801D6A 0x1F801D78 0x1F801D7A */
/* coverage: ps1/modes spu.adsr.attack_lin spu.adsr.attack_exp */
static void tick_adsr(ps1_voice *v, uint16_t a, uint16_t b)
{
    /* Only attack tests its transition before the rate is selected. */
    if (v->phase == ATTACK && v->env == INT16_MAX)
        v->phase = DECAY;
    switch (v->phase) {
    case ATTACK:
        v->env = tick_gain(&v->adsr, v->env, (a >> 8) & 127, false, false, a & 0x8000);
        break;
    /* coverage: ps1/modes spu.adsr.decay */
    case DECAY:
        v->env = tick_gain(&v->adsr, v->env, ((a >> 4) & 15) * 4, true, false, true);
        if (v->env < 2048 * (1 + (a & 15)))
            v->phase = SUSTAIN;
        break;
    /* coverage: ps1/modes spu.adsr.sustain spu.adsr.release */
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

/* coverage: ps1/registers 0x1F801C00 0x1F801C02 0x1F801C10 0x1F801C12 */
/* coverage: ps1/registers 0x1F801C20 0x1F801C22 0x1F801C30 0x1F801C32 */
/* coverage: ps1/registers 0x1F801C40 0x1F801C42 0x1F801C50 0x1F801C52 */
/* coverage: ps1/registers 0x1F801C60 0x1F801C62 0x1F801C70 0x1F801C72 */
/* coverage: ps1/registers 0x1F801C80 0x1F801C82 0x1F801C90 0x1F801C92 */
/* coverage: ps1/registers 0x1F801CA0 0x1F801CA2 0x1F801CB0 0x1F801CB2 */
/* coverage: ps1/registers 0x1F801CC0 0x1F801CC2 0x1F801CD0 0x1F801CD2 */
/* coverage: ps1/registers 0x1F801CE0 0x1F801CE2 0x1F801CF0 0x1F801CF2 */
/* coverage: ps1/registers 0x1F801D00 0x1F801D02 0x1F801D10 0x1F801D12 */
/* coverage: ps1/registers 0x1F801D20 0x1F801D22 0x1F801D30 0x1F801D32 */
/* coverage: ps1/registers 0x1F801D40 0x1F801D42 0x1F801D50 0x1F801D52 */
/* coverage: ps1/registers 0x1F801D60 0x1F801D62 0x1F801D70 0x1F801D72 */
/* coverage: ps1/modes spu.vol.fixed spu.sweep */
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

/* coverage: ps1/modes spu.adpcm */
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

/* coverage: ps1/registers 0x1F801C0E 0x1F801C1E 0x1F801C2E 0x1F801C3E 0x1F801C4E 0x1F801C5E */
/* coverage: ps1/registers 0x1F801C6E 0x1F801C7E 0x1F801C8E 0x1F801C9E 0x1F801CAE 0x1F801CBE */
/* coverage: ps1/registers 0x1F801CCE 0x1F801CDE 0x1F801CEE 0x1F801CFE 0x1F801D0E 0x1F801D1E */
/* coverage: ps1/registers 0x1F801D2E 0x1F801D3E 0x1F801D4E 0x1F801D5E 0x1F801D6E 0x1F801D7E */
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

/* coverage: ps1/modes spu.gauss */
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

/* coverage: ps1/registers 0x1F801C04 0x1F801C14 0x1F801C24 0x1F801C34 0x1F801C44 0x1F801C54 */
/* coverage: ps1/registers 0x1F801C64 0x1F801C74 0x1F801C84 0x1F801C94 0x1F801CA4 0x1F801CB4 */
/* coverage: ps1/registers 0x1F801CC4 0x1F801CD4 0x1F801CE4 0x1F801CF4 0x1F801D04 0x1F801D14 */
/* coverage: ps1/registers 0x1F801D24 0x1F801D34 0x1F801D44 0x1F801D54 0x1F801D64 0x1F801D74 */
/* coverage: ps1/modes spu.pmon */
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

/* coverage: ps1/registers 0x1F801C06 0x1F801C16 0x1F801C26 0x1F801C36 0x1F801C46 0x1F801C56 */
/* coverage: ps1/registers 0x1F801C66 0x1F801C76 0x1F801C86 0x1F801C96 0x1F801CA6 0x1F801CB6 */
/* coverage: ps1/registers 0x1F801CC6 0x1F801CD6 0x1F801CE6 0x1F801CF6 0x1F801D06 0x1F801D16 */
/* coverage: ps1/registers 0x1F801D26 0x1F801D36 0x1F801D46 0x1F801D56 0x1F801D66 0x1F801D76 */
/* coverage: ps1/modes spu.keyon */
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
    /* coverage: ps1/registers 0x1F801DB0 0x1F801DB2 */
    /* coverage: ps1/modes spu.cd */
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
    /* coverage: ps1/registers 0x1F801D90 0x1F801D92 */
    uint32_t modulation = mask_pair(s, 0x190);
    /* coverage: ps1/registers 0x1F801D94 0x1F801D96 */
    uint32_t noise = mask_pair(s, 0x194);
    /* coverage: ps1/registers 0x1F801D98 0x1F801D9A */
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
        /* coverage: ps1/registers 0x1F801E00 0x1F801E02 0x1F801E04 0x1F801E06 0x1F801E08 0x1F801E0A */
        /* coverage: ps1/registers 0x1F801E0C 0x1F801E0E 0x1F801E10 0x1F801E12 0x1F801E14 0x1F801E16 */
        /* coverage: ps1/registers 0x1F801E18 0x1F801E1A 0x1F801E1C 0x1F801E1E 0x1F801E20 0x1F801E22 */
        /* coverage: ps1/registers 0x1F801E24 0x1F801E26 0x1F801E28 0x1F801E2A 0x1F801E2C 0x1F801E2E */
        /* coverage: ps1/registers 0x1F801E30 0x1F801E32 0x1F801E34 0x1F801E36 0x1F801E38 0x1F801E3A */
        /* coverage: ps1/registers 0x1F801E3C 0x1F801E3E 0x1F801E40 0x1F801E42 0x1F801E44 0x1F801E46 */
        /* coverage: ps1/registers 0x1F801E48 0x1F801E4A 0x1F801E4C 0x1F801E4E 0x1F801E50 0x1F801E52 */
        /* coverage: ps1/registers 0x1F801E54 0x1F801E56 0x1F801E58 0x1F801E5A 0x1F801E5C 0x1F801E5E */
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
        /* coverage: ps1/registers 0x1F801C0C 0x1F801C1C 0x1F801C2C 0x1F801C3C 0x1F801C4C 0x1F801C5C */
        /* coverage: ps1/registers 0x1F801C6C 0x1F801C7C 0x1F801C8C 0x1F801C9C 0x1F801CAC 0x1F801CBC */
        /* coverage: ps1/registers 0x1F801CCC 0x1F801CDC 0x1F801CEC 0x1F801CFC 0x1F801D0C 0x1F801D1C */
        /* coverage: ps1/registers 0x1F801D2C 0x1F801D3C 0x1F801D4C 0x1F801D5C 0x1F801D6C 0x1F801D7C */
        reg[ENVX] = (uint16_t)v->env;
    }
    /* coverage: ps1/registers 0x1F801D9C 0x1F801D9E */
    /* coverage: ps1/modes spu.endx */
    s->regs[0x19c / 2] = (uint16_t)s->endx;
    s->regs[0x19e / 2] = (uint16_t)(s->endx >> 16);
    /* Unlike voice gains, the new main gains apply immediately. */
    /* coverage: ps1/registers 0x1F801D80 0x1F801D82 0x1F801DB8 0x1F801DBA */
    volumes(s->main_vol, s->main_env, &s->regs[0x180 / 2], &s->regs[0x1b8 / 2]);
    finish_mix(m, &mix, control);
}
