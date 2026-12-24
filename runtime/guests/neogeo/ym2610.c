/**
 * @file ym2610.c
 * @brief The YM2610 (OPNB): a C port of the YM2610 logic of ymfm
 * (https://github.com/aaronsgiles/ymfm, BSD-3-Clause, Copyright (c) 2021
 * Aaron Giles; the notice is in runtime/guests/neogeo/NOTICE). It follows
 * ymfm's operator, channel and engine steps, its prepare cadence and active
 * channel mask, the SSG's 2:9 resampler and the two ADPCM engines, so the
 * samples match ymfm's at its minimum and medium fidelity.
 */
#include "ym2610.h"

#include "ym2610_tables.h"

#include <string.h>

enum {
    EG_ATTACK = 1,
    EG_DECAY = 2,
    EG_SUSTAIN = 3,
    EG_RELEASE = 4
};

enum {
    EG_QUIET = 0x380,
    PHASE_STEP_DYNAMIC = 1,
    ALL_CHANNELS = 0x3f,
    FM_MASK = 0x36,
    OPERATORS_X_PRESCALE = 24 * 6,
    EOS_FLAGS_MASK = 0xbf,
    B_EOS = 0x01,
    B_BRDY = 0x02,
    B_PLAYING = 0x04,
    STEP_MIN = 127,
    STEP_MAX = 24576
};

static inline uint32_t bits(uint32_t value, int start, int length)
{
    return (value >> start) & ((1u << length) - 1u);
}

static inline int32_t clampi(int32_t value, int32_t lo, int32_t hi)
{
    if (value < lo)
        return lo;
    if (value > hi)
        return hi;
    return value;
}

static const uint8_t op_map[6][4] = {
    {0, 6, 3, 9}, {1, 7, 4, 10}, {2, 8, 5, 11}, {12, 18, 15, 21}, {13, 19, 16, 22}, {14, 20, 17, 23},
};

static uint32_t channel_offset(uint32_t chnum)
{
    return (chnum % 3) + 0x100 * (chnum / 3);
}

static uint32_t operator_offset(uint32_t opnum)
{
    return (opnum % 12) + ((opnum % 12) / 3) + 0x100 * (opnum / 12);
}

static inline uint32_t rbyte(const neogeo_ym2610 *y, uint32_t offset, int start, int count, uint32_t extra)
{
    return bits(y->regs[offset + extra], start, count);
}

static inline uint32_t rword(const neogeo_ym2610 *y, uint32_t o1, int s1, int c1, uint32_t o2, int s2, int c2,
                             uint32_t extra)
{
    return (rbyte(y, o1, s1, c1, extra) << c2) | rbyte(y, o2, s2, c2, extra);
}

static uint32_t ch_block_freq(const neogeo_ym2610 *y, uint32_t choffs)
{
    return rword(y, 0xa4, 0, 6, 0xa0, 0, 8, choffs);
}

static uint32_t multi_block_freq(const neogeo_ym2610 *y, uint32_t num)
{
    return rword(y, 0xac, 0, 6, 0xa8, 0, 8, num);
}

static uint32_t abs_sin_attenuation(uint32_t input)
{
    if (bits(input, 8, 1))
        input = ~input;
    return ym2610_sin_table[input & 0xff];
}

static uint32_t waveform(uint32_t index)
{
    return abs_sin_attenuation(index) | (bits(index, 9, 1) << 15);
}

static uint32_t attenuation_to_volume(uint32_t input)
{
    return (uint32_t)ym2610_power_table[input & 0xff] >> (input >> 8);
}

static uint32_t attenuation_increment(uint32_t rate, uint32_t index)
{
    return bits(ym2610_increment_table[rate], (int)(4 * index), 4);
}

static int32_t detune_adjustment(uint32_t detune, uint32_t keycode)
{
    int32_t result = ym2610_detune_table[keycode * 4 + (detune & 3)];
    return bits(detune, 2, 1) ? -result : result;
}

static int32_t lfo_pm_phase_adjustment(uint32_t fnum_bits, uint32_t sens, int32_t lfo_raw_pm)
{
    int32_t abs_pm = (lfo_raw_pm < 0) ? -lfo_raw_pm : lfo_raw_pm;
    uint32_t shifts = ym2610_lfo_pm_shifts[sens * 8 + bits((uint32_t)abs_pm, 0, 3)];
    int32_t adjust = (int32_t)((fnum_bits >> bits(shifts, 0, 4)) + (fnum_bits >> bits(shifts, 4, 4)));
    if (sens > 5)
        adjust <<= sens - 5;
    adjust >>= 2;
    return (lfo_raw_pm < 0) ? -adjust : adjust;
}

static uint32_t effective_rate(uint32_t rawrate, uint32_t ksr)
{
    if (rawrate == 0)
        return 0;
    uint32_t r = rawrate + ksr;
    return r < 63 ? r : 63;
}

static uint32_t compute_phase_step(const neogeo_ym2610 *y, uint32_t choffs, const neogeo_ym2610_op *op,
                                   int32_t lfo_raw_pm)
{
    uint32_t fnum = bits(op->block_freq, 0, 11) << 1;
    uint32_t sens = rbyte(y, 0xb4, 0, 3, choffs);
    if (sens != 0) {
        fnum += (uint32_t)lfo_pm_phase_adjustment(bits(op->block_freq, 4, 7), sens, lfo_raw_pm);
        fnum &= 0xfff;
    }
    uint32_t block = bits(op->block_freq, 11, 3);
    uint32_t phase_step = (fnum << block) >> 2;
    phase_step += (uint32_t)op->detune;
    phase_step &= 0x1ffff;
    return (phase_step * op->multiple) >> 1;
}

static void cache_operator_data(neogeo_ym2610 *y, uint32_t choffs, uint32_t opoffs, neogeo_ym2610_op *op)
{
    uint32_t block_freq = op->block_freq = ch_block_freq(y, choffs);
    if (rbyte(y, 0x27, 6, 2, 0) != 0 && choffs == 2) {
        if (opoffs == 2)
            block_freq = op->block_freq = multi_block_freq(y, 1);
        else if (opoffs == 10)
            block_freq = op->block_freq = multi_block_freq(y, 2);
        else if (opoffs == 6)
            block_freq = op->block_freq = multi_block_freq(y, 0);
    }
    uint32_t keycode = bits(block_freq, 10, 4) << 1;
    keycode |= bits(0xfe80, (int)bits(block_freq, 7, 4), 1);
    op->detune = detune_adjustment(rbyte(y, 0x30, 4, 3, opoffs), keycode);
    op->multiple = rbyte(y, 0x30, 0, 4, opoffs) * 2;
    if (op->multiple == 0)
        op->multiple = 1;
    if (rbyte(y, 0x22, 3, 1, 0) == 0 || rbyte(y, 0xb4, 0, 3, choffs) == 0)
        op->phase_step = compute_phase_step(y, choffs, op, 0);
    else
        op->phase_step = PHASE_STEP_DYNAMIC;
    op->total_level = rbyte(y, 0x40, 0, 7, opoffs) << 3;
    op->eg_sustain = rbyte(y, 0x80, 4, 4, opoffs);
    op->eg_sustain |= (op->eg_sustain + 1) & 0x10;
    op->eg_sustain <<= 5;
    uint32_t ksrval = keycode >> (rbyte(y, 0x50, 6, 2, opoffs) ^ 3);
    op->eg_rate[EG_ATTACK] = (uint8_t)effective_rate(rbyte(y, 0x50, 0, 5, opoffs) * 2, ksrval);
    op->eg_rate[EG_DECAY] = (uint8_t)effective_rate(rbyte(y, 0x60, 0, 5, opoffs) * 2, ksrval);
    op->eg_rate[EG_SUSTAIN] = (uint8_t)effective_rate(rbyte(y, 0x70, 0, 5, opoffs) * 2, ksrval);
    op->eg_rate[EG_RELEASE] = (uint8_t)effective_rate(rbyte(y, 0x80, 0, 4, opoffs) * 4 + 2, ksrval);
}

static int32_t clock_noise_and_lfo(neogeo_ym2610 *y)
{
    if (rbyte(y, 0x22, 3, 1, 0) == 0) {
        y->lfo_counter = 0;
        y->lfo_am = 0x3f;
        return 0;
    }
    static const uint8_t lfo_max_count[8] = {109, 78, 72, 68, 63, 45, 9, 6};
    uint32_t subcount = (uint8_t)y->lfo_counter++;
    if (subcount >= lfo_max_count[rbyte(y, 0x22, 0, 3, 0)])
        y->lfo_counter += 0x101 - subcount;
    y->lfo_am = (uint8_t)bits(y->lfo_counter, 8, 6);
    if (bits(y->lfo_counter, 8 + 6, 1) == 0)
        y->lfo_am ^= 0x3f;
    int32_t pm = (int32_t)bits(y->lfo_counter, 10, 3);
    if (bits(y->lfo_counter, 10 + 3, 1))
        pm ^= 7;
    return bits(y->lfo_counter, 10 + 4, 1) ? -pm : pm;
}

static uint32_t lfo_am_offset(const neogeo_ym2610 *y, uint32_t choffs)
{
    uint32_t am_shift = (1u << (rbyte(y, 0xb4, 4, 2, choffs) ^ 3)) - 1;
    return ((uint32_t)y->lfo_am << 1) >> am_shift;
}

static void op_start_attack(neogeo_ym2610 *y, neogeo_ym2610_op *op, uint32_t opoffs, bool is_restart)
{
    if (op->env_state == EG_ATTACK)
        return;
    op->env_state = EG_ATTACK;
    if (!is_restart)
        op->ssg_inverted = (uint8_t)(rbyte(y, 0x90, 3, 1, opoffs) & bits(rbyte(y, 0x90, 0, 3, opoffs), 2, 1));
    if (!is_restart)
        op->phase = 0;
    if (op->eg_rate[EG_ATTACK] >= 62)
        op->env_attenuation = 0;
}

static void op_start_release(neogeo_ym2610_op *op)
{
    if (op->env_state >= EG_RELEASE)
        return;
    op->env_state = EG_RELEASE;
    if (op->ssg_inverted) {
        op->env_attenuation = (uint16_t)((0x200 - op->env_attenuation) & 0x3ff);
        op->ssg_inverted = 0;
    }
}

static void op_clock_keystate(neogeo_ym2610 *y, neogeo_ym2610_op *op, uint32_t opoffs, uint32_t keystate)
{
    if ((keystate ^ op->key_state) != 0) {
        op->key_state = (uint8_t)keystate;
        if (keystate != 0)
            op_start_attack(y, op, opoffs, false);
        else
            op_start_release(op);
    }
}

static bool op_prepare(neogeo_ym2610 *y, uint32_t opnum, uint32_t choffs)
{
    neogeo_ym2610_op *op = &y->ops[opnum];
    uint32_t opoffs = operator_offset(opnum);
    cache_operator_data(y, choffs, opoffs, op);
    op_clock_keystate(y, op, opoffs, op->keyon_live != 0);
    op->keyon_live &= (uint8_t)~(1u << 2);
    return op->env_state != EG_RELEASE || op->env_attenuation < EG_QUIET;
}

static void op_clock_ssg_eg_state(neogeo_ym2610 *y, neogeo_ym2610_op *op, uint32_t opoffs)
{
    if (!bits(op->env_attenuation, 9, 1))
        return;
    uint32_t mode = rbyte(y, 0x90, 0, 3, opoffs);
    if (bits(mode, 0, 1)) {
        op->ssg_inverted = (uint8_t)(bits(mode, 2, 1) ^ bits(mode, 1, 1));
        if (op->env_state != EG_ATTACK)
            op->env_attenuation = op->ssg_inverted ? 0x200 : 0x3ff;
    } else {
        op->ssg_inverted ^= (uint8_t)bits(mode, 1, 1);
        if (op->env_state == EG_DECAY || op->env_state == EG_SUSTAIN)
            op_start_attack(y, op, opoffs, true);
        if (bits(mode, 1, 1) == 0)
            op->phase = 0;
    }
    if (op->env_state == EG_RELEASE)
        op->env_attenuation = 0x3ff;
}

static void op_clock_envelope(neogeo_ym2610 *y, neogeo_ym2610_op *op, uint32_t opoffs, uint32_t env_counter)
{
    if (op->env_state == EG_ATTACK && op->env_attenuation == 0)
        op->env_state = EG_DECAY;
    if (op->env_state == EG_DECAY && op->env_attenuation >= op->eg_sustain)
        op->env_state = EG_SUSTAIN;
    uint32_t rate = op->eg_rate[op->env_state];
    uint32_t rate_shift = rate >> 2;
    env_counter <<= rate_shift;
    if (bits(env_counter, 0, 11) != 0)
        return;
    uint32_t relevant_bits = bits(env_counter, (rate_shift <= 11) ? 11 : (int)rate_shift, 3);
    uint32_t increment = attenuation_increment(rate, relevant_bits);
    if (op->env_state == EG_ATTACK) {
        if (rate < 62)
            op->env_attenuation = (uint16_t)(op->env_attenuation + ((~(uint32_t)op->env_attenuation * increment) >> 4));
    } else {
        if (!rbyte(y, 0x90, 3, 1, opoffs))
            op->env_attenuation = (uint16_t)(op->env_attenuation + increment);
        else if (op->env_attenuation < 0x200)
            op->env_attenuation = (uint16_t)(op->env_attenuation + 4 * increment);
        if (op->env_attenuation >= 0x400)
            op->env_attenuation = 0x3ff;
    }
}

static void op_clock(neogeo_ym2610 *y, uint32_t opnum, uint32_t choffs, uint32_t env_counter, int32_t lfo_raw_pm)
{
    neogeo_ym2610_op *op = &y->ops[opnum];
    uint32_t opoffs = operator_offset(opnum);
    if (rbyte(y, 0x90, 3, 1, opoffs))
        op_clock_ssg_eg_state(y, op, opoffs);
    else
        op->ssg_inverted = 0;
    if (bits(env_counter, 0, 2) == 0)
        op_clock_envelope(y, op, opoffs, env_counter >> 2);
    uint32_t phase_step = op->phase_step;
    if (phase_step == PHASE_STEP_DYNAMIC)
        phase_step = compute_phase_step(y, choffs, op, lfo_raw_pm);
    op->phase += phase_step;
}

static uint32_t op_phase(const neogeo_ym2610_op *op)
{
    return op->phase >> 10;
}

static uint32_t envelope_attenuation(const neogeo_ym2610 *y, const neogeo_ym2610_op *op, uint32_t opoffs,
                                     uint32_t am_offset)
{
    uint32_t result = op->env_attenuation;
    if (op->ssg_inverted)
        result = (0x200 - result) & 0x3ff;
    if (rbyte(y, 0x60, 7, 1, opoffs))
        result += am_offset;
    result += op->total_level;
    return result < 0x3ff ? result : 0x3ff;
}

static int32_t compute_volume(const neogeo_ym2610 *y, uint32_t opnum, uint32_t phase, uint32_t am_offset)
{
    const neogeo_ym2610_op *op = &y->ops[opnum];
    if (op->env_attenuation > EG_QUIET)
        return 0;
    uint32_t sin_attenuation = waveform(phase & 0x3ff);
    uint32_t env_attenuation = envelope_attenuation(y, op, operator_offset(opnum), am_offset) << 2;
    int32_t result = (int32_t)attenuation_to_volume((sin_attenuation & 0x7fff) + env_attenuation);
    return bits(sin_attenuation, 15, 1) ? -result : result;
}

static void channel_keyonoff(neogeo_ym2610 *y, uint32_t chnum, uint32_t states, uint32_t type)
{
    for (uint32_t opnum = 0; opnum < 4; opnum++) {
        neogeo_ym2610_op *op = &y->ops[y->ch[chnum].op[opnum]];
        op->keyon_live = (uint8_t)((op->keyon_live & ~(1u << type)) | (bits(states, (int)opnum, 1) << type));
    }
}

static bool channel_prepare(neogeo_ym2610 *y, uint32_t chnum)
{
    uint32_t active_mask = 0;
    for (uint32_t opnum = 0; opnum < 4; opnum++)
        if (op_prepare(y, y->ch[chnum].op[opnum], y->ch[chnum].choffs))
            active_mask |= 1u << opnum;
    return active_mask != 0;
}

static void channel_clock(neogeo_ym2610 *y, uint32_t chnum, uint32_t env_counter, int32_t lfo_raw_pm)
{
    neogeo_ym2610_channel *c = &y->ch[chnum];
    c->feedback[0] = c->feedback[1];
    c->feedback[1] = c->feedback_in;
    for (uint32_t opnum = 0; opnum < 4; opnum++)
        op_clock(y, c->op[opnum], c->choffs, env_counter, lfo_raw_pm);
}

static void add_to_output(const neogeo_ym2610 *y, uint32_t choffs, int32_t out[2], int32_t value)
{
    if (rbyte(y, 0xb4, 7, 1, choffs))
        out[0] += value;
    if (rbyte(y, 0xb4, 6, 1, choffs))
        out[1] += value;
}

#define ALGORITHM(op2in, op3in, op4in, op1out, op2out, op3out) \
    ((op2in) | ((op3in) << 1) | ((op4in) << 4) | ((op1out) << 7) | ((op2out) << 8) | ((op3out) << 9))

static const uint16_t algorithm_ops[8] = {
    ALGORITHM(1, 2, 3, 0, 0, 0), ALGORITHM(0, 5, 3, 0, 0, 0), ALGORITHM(0, 2, 6, 0, 0, 0),
    ALGORITHM(1, 0, 7, 0, 0, 0), ALGORITHM(1, 0, 3, 0, 1, 0), ALGORITHM(1, 1, 1, 0, 1, 1),
    ALGORITHM(1, 0, 0, 0, 1, 1), ALGORITHM(0, 0, 0, 1, 1, 1),
};

static void channel_output(neogeo_ym2610 *y, uint32_t chnum, int32_t out[2], uint32_t rshift, int32_t clipmax)
{
    neogeo_ym2610_channel *c = &y->ch[chnum];
    uint32_t choffs = c->choffs;
    const uint8_t *o = c->op;
    uint32_t am_offset = lfo_am_offset(y, choffs);
    int32_t opmod = 0;
    uint32_t feedback = rbyte(y, 0xb0, 3, 3, choffs);
    if (feedback != 0)
        opmod = (c->feedback[0] + c->feedback[1]) >> (10 - feedback);
    c->feedback_in = (int16_t)compute_volume(y, o[0], op_phase(&y->ops[o[0]]) + (uint32_t)opmod, am_offset);
    int32_t op1value = c->feedback_in;
    if (rbyte(y, 0xb4, 6, 2, choffs) == 0)
        return;
    uint32_t alg_ops = algorithm_ops[rbyte(y, 0xb0, 0, 3, choffs)];
    int16_t opout[8];
    opout[0] = 0;
    opout[1] = (int16_t)op1value;
    opmod = opout[bits(alg_ops, 0, 1)] >> 1;
    opout[2] = (int16_t)compute_volume(y, o[1], op_phase(&y->ops[o[1]]) + (uint32_t)opmod, am_offset);
    opout[5] = (int16_t)(opout[1] + opout[2]);
    opmod = opout[bits(alg_ops, 1, 3)] >> 1;
    opout[3] = (int16_t)compute_volume(y, o[2], op_phase(&y->ops[o[2]]) + (uint32_t)opmod, am_offset);
    opout[6] = (int16_t)(opout[1] + opout[3]);
    opout[7] = (int16_t)(opout[2] + opout[3]);
    opmod = opout[bits(alg_ops, 4, 3)] >> 1;
    int32_t result = compute_volume(y, o[3], op_phase(&y->ops[o[3]]) + (uint32_t)opmod, am_offset);
    result >>= rshift;
    int32_t clipmin = -clipmax - 1;
    if (bits(alg_ops, 7, 1) != 0)
        result = clampi(result + (opout[1] >> rshift), clipmin, clipmax);
    if (bits(alg_ops, 8, 1) != 0)
        result = clampi(result + (opout[2] >> rshift), clipmin, clipmax);
    if (bits(alg_ops, 9, 1) != 0)
        result = clampi(result + (opout[3] >> rshift), clipmin, clipmax);
    add_to_output(y, choffs, out, result);
}

static void check_interrupts(neogeo_ym2610 *y)
{
    uint8_t old_state = y->irq_state;
    y->irq_state = ((y->status & y->irq_mask) != 0);
    if (old_state != y->irq_state && y->irq)
        y->irq(y->user, y->irq_state != 0);
}

static void set_reset_status(neogeo_ym2610 *y, uint8_t set, uint8_t reset)
{
    y->status = (uint8_t)((y->status | set) & ~(reset | 0x80));
    check_interrupts(y);
}

static void update_timer(neogeo_ym2610 *y, uint32_t tnum, uint32_t enable, int32_t delta_clocks)
{
    if (enable && !y->timer_running[tnum]) {
        int32_t period;
        if (tnum == 0)
            period = (int32_t)(1024 - rword(y, 0x24, 0, 8, 0x25, 0, 2, 0));
        else
            period = (int32_t)(16 * (256 - rbyte(y, 0x26, 0, 8, 0)));
        period += delta_clocks;
        y->timer_expiry[tnum] = (int64_t)y->now + (int64_t)period * OPERATORS_X_PRESCALE;
        y->timer_running[tnum] = 1;
    } else if (!enable) {
        y->timer_expiry[tnum] = -1;
        y->timer_running[tnum] = 0;
    }
}

static void engine_timer_expired(neogeo_ym2610 *y, uint32_t tnum)
{
    if (tnum == 0 && rbyte(y, 0x27, 2, 1, 0))
        set_reset_status(y, 0x01, 0);
    else if (tnum == 1 && rbyte(y, 0x27, 3, 1, 0))
        set_reset_status(y, 0x02, 0);
    if (tnum == 0 && rbyte(y, 0x27, 6, 2, 0) == 2) {
        channel_keyonoff(y, 2, 0xf, 2);
        y->modified_channels |= 1u << 2;
    }
    y->timer_running[tnum] = 0;
    update_timer(y, tnum, 1, 0);
}

static void engine_mode_write(neogeo_ym2610 *y, uint8_t data)
{
    y->modified_channels = ALL_CHANNELS;
    y->regs[0x27] = data;
    uint8_t reset_mask = 0;
    if (rbyte(y, 0x27, 5, 1, 0))
        reset_mask |= 0x02;
    if (rbyte(y, 0x27, 4, 1, 0))
        reset_mask |= 0x01;
    set_reset_status(y, 0, reset_mask);
    update_timer(y, 1, rbyte(y, 0x27, 1, 1, 0), -(int32_t)(y->total_clocks & 15));
    update_timer(y, 0, rbyte(y, 0x27, 0, 1, 0), 0);
}

static void regs_write(neogeo_ym2610 *y, uint32_t index, uint8_t data, uint32_t *channel, uint32_t *opmask,
                       bool *keyon)
{
    *keyon = false;
    if ((index & 0xf0) == 0xa0) {
        if (bits(index, 0, 2) == 3)
            return;
        uint32_t latchindex = 0xb8 | bits(index, 3, 1) | (index & 0x100);
        if (bits(index, 2, 1))
            y->regs[latchindex] = data | 0x80;
        else if (bits(y->regs[latchindex], 7, 1)) {
            y->regs[index] = data;
            y->regs[index | 4] = y->regs[latchindex] & 0x3f;
            y->regs[latchindex] = 0;
        }
        return;
    }
    if ((index & 0xf8) == 0xb8)
        return;
    y->regs[index] = data;
    if (index == 0x28) {
        *channel = bits(data, 0, 2);
        if (*channel == 3)
            return;
        *channel += bits(data, 2, 1) * 3;
        *opmask = bits(data, 4, 4);
        *keyon = true;
    }
}

static void fm_write(neogeo_ym2610 *y, uint32_t regnum, uint8_t data)
{
    if (regnum == 0x27) {
        engine_mode_write(y, data);
        return;
    }
    y->modified_channels = ALL_CHANNELS;
    uint32_t keyon_channel = 0;
    uint32_t keyon_opmask = 0;
    bool keyon;
    regs_write(y, regnum, data, &keyon_channel, &keyon_opmask, &keyon);
    if (keyon && keyon_channel < 6)
        channel_keyonoff(y, keyon_channel, keyon_opmask, 0);
}

static uint32_t fm_clock(neogeo_ym2610 *y, uint32_t chanmask)
{
    y->total_clocks++;
    if (y->modified_channels != 0 || y->prepare_count++ >= 4096) {
        y->active_channels = 0;
        for (uint32_t chnum = 0; chnum < 6; chnum++)
            if (bits(chanmask, (int)chnum, 1))
                if (channel_prepare(y, chnum))
                    y->active_channels |= 1u << chnum;
        y->modified_channels = y->prepare_count = 0;
    }
    if (bits(++y->env_counter, 0, 2) == 3)
        y->env_counter += 1;
    int32_t lfo_raw_pm = clock_noise_and_lfo(y);
    for (uint32_t chnum = 0; chnum < 6; chnum++)
        if (bits(chanmask, (int)chnum, 1))
            channel_clock(y, chnum, y->env_counter, lfo_raw_pm);
    return y->env_counter;
}

static void fm_output(neogeo_ym2610 *y, int32_t out[2], uint32_t rshift, int32_t clipmax, uint32_t chanmask)
{
    chanmask &= y->active_channels;
    for (uint32_t chnum = 0; chnum < 6; chnum++)
        if (bits(chanmask, (int)chnum, 1))
            channel_output(y, chnum, out, rshift, clipmax);
}

static uint8_t rom_a(neogeo_ym2610 *y, uint32_t address)
{
    return y->read_a ? y->read_a(y->user, address) : 0;
}

static uint8_t rom_b(neogeo_ym2610 *y, uint32_t address)
{
    return y->read_b ? y->read_b(y->user, address) : 0;
}

static void adpcm_a_keyonoff(neogeo_ym2610 *y, uint32_t chnum, bool on)
{
    neogeo_ym2610_adpcm_a *c = &y->adpcm_a[chnum];
    c->playing = on;
    if (c->playing) {
        c->curaddress = (uint32_t)(y->adpcm_a_regs[chnum + 0x10] | (y->adpcm_a_regs[chnum + 0x18] << 8)) << 8;
        c->curnibble = 0;
        c->curbyte = 0;
        c->accumulator = 0;
        c->step_index = 0;
    }
}

static bool adpcm_a_clock_channel(neogeo_ym2610 *y, uint32_t chnum)
{
    neogeo_ym2610_adpcm_a *c = &y->adpcm_a[chnum];
    if (c->playing == 0) {
        c->accumulator = 0;
        return false;
    }
    uint8_t data;
    if (c->curnibble == 0) {
        uint32_t end = (uint32_t)((y->adpcm_a_regs[chnum + 0x20] | (y->adpcm_a_regs[chnum + 0x28] << 8)) + 1) << 8;
        if (((c->curaddress ^ end) & 0xfffff) == 0) {
            c->playing = c->accumulator = 0;
            return true;
        }
        c->curbyte = rom_a(y, c->curaddress++);
        data = (uint8_t)(c->curbyte >> 4);
        c->curnibble = 1;
    } else {
        data = (uint8_t)(c->curbyte & 0xf);
        c->curnibble = 0;
    }
    int32_t delta = (2 * (int32_t)bits(data, 0, 3) + 1) * ym2610_adpcm_a_steps[c->step_index] / 8;
    if (bits(data, 3, 1))
        delta = -delta;
    c->accumulator = (c->accumulator + delta) & 0xfff;
    static const int8_t step_inc[8] = {-1, -1, -1, -1, 2, 5, 7, 9};
    c->step_index = clampi(c->step_index + step_inc[bits(data, 0, 3)], 0, 48);
    return false;
}

static uint32_t adpcm_a_clock(neogeo_ym2610 *y, uint32_t chanmask)
{
    uint32_t result = 0;
    for (uint32_t chnum = 0; chnum < 6; chnum++)
        if (bits(chanmask, (int)chnum, 1))
            if (adpcm_a_clock_channel(y, chnum))
                result |= 1u << chnum;
    return result;
}

static void adpcm_a_output(neogeo_ym2610 *y, int32_t out[2], uint32_t chanmask)
{
    for (uint32_t chnum = 0; chnum < 6; chnum++) {
        if (!bits(chanmask, (int)chnum, 1))
            continue;
        const neogeo_ym2610_adpcm_a *c = &y->adpcm_a[chnum];
        uint8_t reg = y->adpcm_a_regs[chnum + 0x08];
        int vol = (int)((bits(reg, 0, 5) ^ 0x1f) + (bits(y->adpcm_a_regs[0x01], 0, 6) ^ 0x3f));
        if (vol >= 63)
            continue;
        int8_t mul = (int8_t)(15 - (vol & 7));
        uint8_t shift = (uint8_t)(4 + 1 + (vol >> 3));
        int16_t value = (int16_t)((((int16_t)(c->accumulator << 4) * mul) >> shift) & ~3);
        if (bits(reg, 7, 1))
            out[0] += value;
        if (bits(reg, 6, 1))
            out[1] += value;
    }
}

static void adpcm_a_write(neogeo_ym2610 *y, uint32_t regnum, uint8_t data)
{
    y->adpcm_a_regs[regnum] = data;
    if (regnum == 0x00)
        for (uint32_t chnum = 0; chnum < 6; chnum++)
            if (bits(data, (int)chnum, 1))
                adpcm_a_keyonoff(y, chnum, bits((uint32_t)~data, 7, 1) != 0);
}

static uint32_t b_start(const neogeo_ym2610 *y)
{
    return y->adpcm_b_regs[0x02] | ((uint32_t)y->adpcm_b_regs[0x03] << 8);
}

static uint32_t b_end(const neogeo_ym2610 *y)
{
    return y->adpcm_b_regs[0x04] | ((uint32_t)y->adpcm_b_regs[0x05] << 8);
}

static uint32_t b_limit(const neogeo_ym2610 *y)
{
    return y->adpcm_b_regs[0x0c] | ((uint32_t)y->adpcm_b_regs[0x0d] << 8);
}

static uint32_t b_delta_n(const neogeo_ym2610 *y)
{
    return y->adpcm_b_regs[0x09] | ((uint32_t)y->adpcm_b_regs[0x0a] << 8);
}

static bool b_at_limit(const neogeo_ym2610 *y)
{
    return y->adpcm_b.curaddress == (((b_limit(y) + 1) << 8) - 1);
}

static bool b_at_end(const neogeo_ym2610 *y)
{
    return y->adpcm_b.curaddress == (((b_end(y) + 1) << 8) - 1);
}

static void adpcm_b_channel_reset(neogeo_ym2610 *y)
{
    neogeo_ym2610_adpcm_b *b = &y->adpcm_b;
    b->status = B_BRDY;
    b->curnibble = 0;
    b->curbyte = 0;
    b->dummy_read = 0;
    b->position = 0;
    b->curaddress = 0;
    b->accumulator = 0;
    b->prev_accum = 0;
    b->step = STEP_MIN;
}

static void adpcm_b_load_start(neogeo_ym2610 *y)
{
    neogeo_ym2610_adpcm_b *b = &y->adpcm_b;
    b->status = (b->status & ~(uint32_t)B_EOS) | B_PLAYING;
    b->curaddress = bits(y->adpcm_b_regs[0x00], 5, 1) ? (b_start(y) << 8) : 0;
    b->curnibble = 0;
    b->curbyte = 0;
    b->position = 0;
    b->accumulator = 0;
    b->prev_accum = 0;
    b->step = STEP_MIN;
}

static void adpcm_b_clock(neogeo_ym2610 *y)
{
    neogeo_ym2610_adpcm_b *b = &y->adpcm_b;
    uint8_t r0 = y->adpcm_b_regs[0x00];
    bool execute = bits(r0, 7, 1), record = bits(r0, 6, 1), external = bits(r0, 5, 1), repeat = bits(r0, 4, 1);
    if (!execute || record || (b->status & B_PLAYING) == 0) {
        b->status &= ~(uint32_t)B_PLAYING;
        return;
    }
    uint32_t position = b->position + b_delta_n(y);
    b->position = (uint16_t)position;
    if (position < 0x10000)
        return;
    if (b->curnibble == 0) {
        if (external)
            b->curbyte = rom_b(y, b->curaddress);
    }
    uint8_t data = (uint8_t)((uint8_t)(b->curbyte << (4 * b->curnibble)) >> 4);
    b->curnibble ^= 1;
    if (b->curnibble == 0) {
        if (external) {
            if (b_at_end(y)) {
                if (repeat)
                    adpcm_b_load_start(y);
                else {
                    b->accumulator = 0;
                    b->prev_accum = 0;
                    b->status = (b->status & ~(uint32_t)B_PLAYING) | B_EOS;
                    return;
                }
            } else if (b_at_limit(y))
                b->curaddress = 0;
            else {
                b->curaddress++;
                b->curaddress &= 0xffffff;
            }
        } else {
            b->curbyte = y->adpcm_b_regs[0x08];
            b->status |= B_BRDY;
        }
    }
    b->prev_accum = b->accumulator;
    int32_t delta = (2 * (int32_t)bits(data, 0, 3) + 1) * b->step / 8;
    if (bits(data, 3, 1))
        delta = -delta;
    b->accumulator = clampi(b->accumulator + delta, -32768, 32767);
    static const uint8_t step_scale[8] = {57, 57, 57, 57, 77, 102, 128, 153};
    b->step = clampi((b->step * step_scale[bits(data, 0, 3)]) / 64, STEP_MIN, STEP_MAX);
}

static void adpcm_b_output(const neogeo_ym2610 *y, int32_t out[2], uint32_t rshift)
{
    const neogeo_ym2610_adpcm_b *b = &y->adpcm_b;
    int32_t result = (int32_t)(((int64_t)b->prev_accum * (int32_t)((b->position ^ 0xffff) + 1) +
                                (int64_t)b->accumulator * (int32_t)b->position) >> 16);
    result = (result * (int32_t)y->adpcm_b_regs[0x0b]) >> (8 + rshift);
    if (bits(y->adpcm_b_regs[0x01], 7, 1))
        out[0] += result;
    if (bits(y->adpcm_b_regs[0x01], 6, 1))
        out[1] += result;
}

static void adpcm_b_write(neogeo_ym2610 *y, uint32_t regnum, uint8_t value)
{
    neogeo_ym2610_adpcm_b *b = &y->adpcm_b;
    y->adpcm_b_regs[regnum] = value;
    uint8_t r0 = y->adpcm_b_regs[0x00];
    bool execute = bits(r0, 7, 1), record = bits(r0, 6, 1), external = bits(r0, 5, 1);
    if (regnum == 0x00) {
        if (execute)
            adpcm_b_load_start(y);
        else
            b->status &= ~(uint32_t)B_EOS;
        if (bits(r0, 0, 1))
            adpcm_b_channel_reset(y);
        if (external)
            b->dummy_read = 2;
    } else if (regnum == 0x08) {
        if (execute && !record && !external)
            b->status &= ~(uint32_t)B_BRDY;
        else if (!execute && record && external) {
            if (b->dummy_read != 0) {
                adpcm_b_load_start(y);
                b->dummy_read = 0;
            }
            if (b_at_end(y))
                b->status = B_EOS | B_BRDY;
            else {
                b->curaddress++;
                b->status = B_BRDY;
            }
        }
    }
}

static void ssg_clock(neogeo_ym2610_ssg *s)
{
    for (int chan = 0; chan < 3; chan++) {
        s->tone_count[chan]++;
        uint32_t period = s->regs[2 * chan] | (bits(s->regs[1 + 2 * chan], 0, 4) << 8);
        if (s->tone_count[chan] >= period) {
            s->tone_state[chan] ^= 1;
            s->tone_count[chan] = 0;
        }
    }
    s->noise_count++;
    if ((s->noise_count >> 1) >= bits(s->regs[0x06], 0, 5) && s->noise_count != 1) {
        s->noise_state ^= (bits(s->noise_state, 0, 1) ^ bits(s->noise_state, 3, 1)) << 17;
        s->noise_state >>= 1;
        s->noise_count = 0;
    }
    s->envelope_count++;
    if (s->envelope_count >= (uint32_t)(s->regs[0x0b] | (s->regs[0x0c] << 8))) {
        s->envelope_state++;
        s->envelope_count = 0;
    }
}

static void ssg_output(neogeo_ym2610_ssg *s, int32_t out[3])
{
    uint32_t r13 = s->regs[0x0d];
    uint32_t cont = bits(r13, 3, 1), attack_bit = bits(r13, 2, 1), alt = bits(r13, 1, 1), hold = bits(r13, 0, 1);
    uint32_t envelope_volume;
    if ((hold | (cont ^ 1)) && s->envelope_state >= 32) {
        s->envelope_state = 32;
        envelope_volume = ((attack_bit ^ alt) & cont) ? 31 : 0;
    } else {
        uint32_t attack = attack_bit;
        if (alt)
            attack ^= bits(s->envelope_state, 5, 1);
        envelope_volume = (s->envelope_state & 31) ^ (attack ? 0 : 31);
    }
    for (int chan = 0; chan < 3; chan++) {
        uint32_t noise_on = bits(s->regs[0x07], 3 + chan, 1) | s->noise_state;
        uint32_t tone_on = bits(s->regs[0x07], chan, 1) | s->tone_state[chan];
        uint32_t volume;
        if ((noise_on & tone_on) == 0)
            volume = 0;
        else if (bits(s->regs[0x08 + chan], 4, 1))
            volume = envelope_volume;
        else {
            volume = bits(s->regs[0x08 + chan], 0, 4) * 2;
            if (volume != 0)
                volume |= 1;
        }
        out[chan] = ym2610_ssg_amplitudes[volume];
    }
}

static void ssg_clock_and_add(neogeo_ym2610_ssg *s, int32_t sum[3], int32_t scale)
{
    ssg_clock(s);
    ssg_output(s, s->last);
    for (int i = 0; i < 3; i++)
        sum[i] += s->last[i] * scale;
}

static int32_t ssg_resample_2_9(neogeo_ym2610_ssg *s)
{
    int32_t sum[3] = {0, 0, 0};
    if (bits(s->sampindex, 0, 1) != 0)
        for (int i = 0; i < 3; i++)
            sum[i] += s->last[i];
    ssg_clock_and_add(s, sum, 2);
    ssg_clock_and_add(s, sum, 2);
    ssg_clock_and_add(s, sum, 2);
    ssg_clock_and_add(s, sum, 2);
    if (bits(s->sampindex, 0, 1) == 0)
        ssg_clock_and_add(s, sum, 1);
    s->sampindex++;
    return (sum[0] + sum[1] + sum[2]) * 2 / (3 * 9);
}

static void make_sample(neogeo_ym2610 *y)
{
    uint32_t env_counter = fm_clock(y, FM_MASK);
    if (bits(env_counter, 0, 2) == 0)
        y->eos_status |= (uint8_t)adpcm_a_clock(y, 0x3f);
    adpcm_b_clock(y);
    uint8_t live_eos = ((y->adpcm_b.status & B_EOS) != 0) ? 0x40 : 0x00;
    if (((live_eos ^ y->eos_status) & 0x40) != 0)
        y->eos_status = (uint8_t)((y->eos_status & ~0xc0) | live_eos | (live_eos << 1));
    int32_t out[2] = {0, 0};
    fm_output(y, out, 1, 32767, FM_MASK);
    adpcm_a_output(y, out, 0x3f);
    adpcm_b_output(y, out, 1);
    out[0] = clampi(out[0], -32768, 32767);
    out[1] = clampi(out[1], -32768, 32767);
    neogeo_ym2610_sample s;
    s.left = out[0];
    s.right = out[1];
    s.ssg = ssg_resample_2_9(&y->ssg);
    if (y->count == NEOGEO_YM2610_BUF) {
        y->head = (y->head + 1) % NEOGEO_YM2610_BUF;
        y->count--;
        y->dropped++;
    }
    y->buf[(y->head + y->count) % NEOGEO_YM2610_BUF] = s;
    y->count++;
    y->samples++;
}

void neogeo_ym2610_reset(neogeo_ym2610 *y, void *user, neogeo_ym2610_rom_fn read_a, neogeo_ym2610_rom_fn read_b,
                         neogeo_ym2610_irq_fn irq)
{
    memset(y, 0, sizeof *y);
    y->user = user;
    y->read_a = read_a;
    y->read_b = read_b;
    y->irq = irq;
    y->irq_mask = 3;
    y->active_channels = ALL_CHANNELS;
    y->modified_channels = ALL_CHANNELS;
    y->regs[0xb4] = y->regs[0xb5] = y->regs[0xb6] = 0xc0;
    y->regs[0x1b4] = y->regs[0x1b5] = y->regs[0x1b6] = 0xc0;
    for (uint32_t opnum = 0; opnum < 24; opnum++) {
        y->ops[opnum].env_attenuation = 0x3ff;
        y->ops[opnum].env_state = EG_RELEASE;
    }
    for (uint32_t chnum = 0; chnum < 6; chnum++) {
        y->ch[chnum].choffs = channel_offset(chnum);
        for (uint32_t i = 0; i < 4; i++)
            y->ch[chnum].op[i] = op_map[chnum][i];
    }
    y->timer_expiry[0] = y->timer_expiry[1] = -1;
    y->ssg.noise_state = 1;
    for (int i = 0x08; i <= 0x0d; i++)
        y->adpcm_a_regs[i] = 0xdf;
    y->adpcm_b_regs[0x0c] = y->adpcm_b_regs[0x0d] = 0xff;
    adpcm_b_channel_reset(y);
    y->flag_mask = EOS_FLAGS_MASK;
}

static void fire_timers_and_samples(neogeo_ym2610 *y, uint64_t until)
{
    for (;;) {
        uint64_t next_sample = (y->samples + 1) * NEOGEO_YM2610_DIV;
        int which = -1;
        uint64_t best = next_sample;
        for (int t = 0; t < 2; t++)
            if (y->timer_expiry[t] >= 0 && (uint64_t)y->timer_expiry[t] < best) {
                best = (uint64_t)y->timer_expiry[t];
                which = t;
            }
        if (best > until)
            break;
        if (which < 0) {
            y->now = best;
            make_sample(y);
        } else {
            y->now = best;
            engine_timer_expired(y, (uint32_t)which);
        }
    }
}

void neogeo_ym2610_catch_up(neogeo_ym2610 *y, uint64_t until)
{
    fire_timers_and_samples(y, until);
    if (until > y->now)
        y->now = until;
}

static void set_busy_end(neogeo_ym2610 *y)
{
    y->busy_end = y->now + 32 * 6;
}

void neogeo_ym2610_write(neogeo_ym2610 *y, uint64_t time, uint32_t port, uint8_t data)
{
    neogeo_ym2610_catch_up(y, time);
    switch (port & 3) {
    case 0:
        y->address = data;
        break;
    case 1:
        if (bits(y->address, 8, 1))
            return;
        if (y->address < 0x0e) {
            y->ssg.regs[y->address & 0x0f] = data;
            if ((y->address & 0x0f) == 0x0d)
                y->ssg.envelope_state = 0;
        } else if (y->address < 0x10) {
        } else if (y->address < 0x1c) {
            if (y->address == 0x10)
                data = (uint8_t)((data | 0x20) & ~0x40);
            adpcm_b_write(y, y->address & 0x0f, data);
        } else if (y->address == 0x1c) {
            y->flag_mask = (uint8_t)(~data & EOS_FLAGS_MASK);
            y->eos_status &= (uint8_t)~(data & EOS_FLAGS_MASK);
        } else
            fm_write(y, y->address, data);
        set_busy_end(y);
        break;
    case 2:
        y->address = (uint16_t)(0x100 | data);
        break;
    default:
        if (!bits(y->address, 8, 1))
            return;
        if (y->address < 0x130)
            adpcm_a_write(y, y->address & 0x3f, data);
        else
            fm_write(y, y->address, data);
        set_busy_end(y);
        break;
    }
}

uint8_t neogeo_ym2610_read(neogeo_ym2610 *y, uint64_t time, uint32_t port)
{
    neogeo_ym2610_catch_up(y, time);
    switch (port & 3) {
    case 0: {
        uint8_t result = y->status & 3;
        if (y->now < y->busy_end)
            result |= 0x80;
        return result;
    }
    case 1:
        if (y->address < 0x0e)
            return y->ssg.regs[y->address & 0x0f];
        if (y->address < 0x10)
            return 0xff;
        if (y->address == 0xff)
            return 1;
        return 0;
    case 2:
        return (uint8_t)(y->eos_status & y->flag_mask);
    default:
        return 0;
    }
}

bool neogeo_ym2610_irq_asserted(const neogeo_ym2610 *y)
{
    return y->irq_state != 0;
}

size_t neogeo_ym2610_drain(neogeo_ym2610 *y, neogeo_ym2610_sample *out, size_t max)
{
    size_t n = 0;
    while (n < max && y->count != 0) {
        out[n++] = y->buf[y->head];
        y->head = (y->head + 1) % NEOGEO_YM2610_BUF;
        y->count--;
    }
    return n;
}

void neogeo_ym2610_mix(const neogeo_ym2610_sample *s, int16_t *left, int16_t *right)
{
    *left = (int16_t)clampi(s->left + s->ssg, -32768, 32767);
    *right = (int16_t)clampi(s->right + s->ssg, -32768, 32767);
}
