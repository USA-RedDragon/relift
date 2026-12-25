/**
 * @file sid.h
 * @brief MOS 6581 sound interface device (SID), a C port of floooh's m6581.h
 * (https://github.com/floooh/chips at commit 7ef8776f637a, Copyright (c) 2018
 * Andre Weissflog, zlib licence), which is itself based on tedplay (c) 2012
 * Attila Grosz, used under the Unlicense; see NOTICE. This is an altered
 * source version of that header: the pin masks, the CHIPS_IMPL and
 * CHIPS_ASSERT macros and the all-in-one tick function are replaced by
 * rl_sid_run, rl_sid_read, rl_sid_peek, rl_sid_write and rl_sid_samples over a
 * plain state struct, and the arithmetic is unchanged, so the samples are the
 * same as floooh's for the same register writes at the same cycles.
 *
 * It is not cycle-exact reSID-class sound. Modelled as floooh models them: the
 * three voices' 24-bit phase accumulators with triangle, sawtooth, pulse and
 * noise waveforms, ring modulation and hard sync, the 15-bit LFSR envelope rate
 * counters with the exponential decay and release steps, and a two-integrator
 * state-variable filter (low, band and high pass, resonance, voice routing,
 * voice 3 mute) with a fixed polynomial cutoff curve, then the master volume.
 * Each phi2 cycle makes one output value and the samples are the mean of those
 * values over each output period.
 *
 * Missing: combined waveforms are the crude bit-and approximations of
 * floooh (and the triangle plus sawtooth plus pulse mix keeps floooh's logical
 * and), not the measured analog tables; there is no 6581 against 8580
 * difference (one filter curve, no DC offset, no voice DC, no filter
 * distortion, no external audio input); the noise waveform has no test-bit
 * lock-up behaviour beyond the few bits floooh clears; the output has no
 * DAC nonlinearity and is not resampled with a band limited filter (a box
 * average). POTX and POTY are read from the values the
 * board sets with rl_sid_set_pot, which floooh leaves at 0.
 *
 * Time is the SID's phi2 cycle, a monotonic uint64_t, as in runtime/chips/cia.
 * Every register access must be preceded by rl_sid_run(s, cycle); an access at
 * cycle N happens after N cycles of the chip have completed and before cycle
 * N+1 does. The board picks the output rate at rl_sid_init and drains the mono
 * samples with rl_sid_samples.
 */
#ifndef RELIFT_CHIPS_SID_H
#define RELIFT_CHIPS_SID_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The registers, as the low five bits of the address. */
enum {
    RL_SID_V1_FREQ_LO = 0,
    RL_SID_V1_FREQ_HI = 1,
    RL_SID_V1_PW_LO = 2,
    RL_SID_V1_PW_HI = 3,
    RL_SID_V1_CTRL = 4,
    RL_SID_V1_ATKDEC = 5,
    RL_SID_V1_SUSREL = 6,
    RL_SID_V2_FREQ_LO = 7,
    RL_SID_V2_FREQ_HI = 8,
    RL_SID_V2_PW_LO = 9,
    RL_SID_V2_PW_HI = 10,
    RL_SID_V2_CTRL = 11,
    RL_SID_V2_ATKDEC = 12,
    RL_SID_V2_SUSREL = 13,
    RL_SID_V3_FREQ_LO = 14,
    RL_SID_V3_FREQ_HI = 15,
    RL_SID_V3_PW_LO = 16,
    RL_SID_V3_PW_HI = 17,
    RL_SID_V3_CTRL = 18,
    RL_SID_V3_ATKDEC = 19,
    RL_SID_V3_SUSREL = 20,
    RL_SID_FC_LO = 21,
    RL_SID_FC_HI = 22,
    RL_SID_RES_FILT = 23,
    RL_SID_MODE_VOL = 24,
    RL_SID_POT_X = 25,
    RL_SID_POT_Y = 26,
    RL_SID_OSC3 = 27,
    RL_SID_ENV3 = 28,
    RL_SID_NUM_REGS = 32
};

/** @brief Voice control register bits. */
enum {
    RL_SID_CTRL_GATE = 1 << 0,
    RL_SID_CTRL_SYNC = 1 << 1,
    RL_SID_CTRL_RINGMOD = 1 << 2,
    RL_SID_CTRL_TEST = 1 << 3,
    RL_SID_CTRL_TRIANGLE = 1 << 4,
    RL_SID_CTRL_SAWTOOTH = 1 << 5,
    RL_SID_CTRL_PULSE = 1 << 6,
    RL_SID_CTRL_NOISE = 1 << 7
};

/** @brief Filter routing bits of RES_FILT. */
enum {
    RL_SID_FILTER_FILT1 = 1 << 0,
    RL_SID_FILTER_FILT2 = 1 << 1,
    RL_SID_FILTER_FILT3 = 1 << 2
};

/** @brief Filter mode bits of MODE_VOL (after the shift down by four). */
enum {
    RL_SID_FILTER_LP = 1 << 0,
    RL_SID_FILTER_BP = 1 << 1,
    RL_SID_FILTER_HP = 1 << 2,
    RL_SID_FILTER_3OFF = 1 << 3
};

/** @brief Samples the ring holds before the oldest are dropped. */
#define RL_SID_RING 8192u

/** @brief An envelope generator's state. */
typedef enum rl_sid_env_state {
    RL_SID_ENV_FROZEN,
    RL_SID_ENV_ATTACK,
    RL_SID_ENV_DECAY,
    RL_SID_ENV_RELEASE
} rl_sid_env_state;

/** @brief One voice: wave generator and envelope generator. */
typedef struct rl_sid_voice {
    bool muted;
    uint16_t freq;
    uint16_t pulse_width;
    uint8_t ctrl;
    bool sync;
    uint32_t noise_shift;
    uint32_t wav_accum;
    uint32_t wav_output;
    rl_sid_env_state env_state;
    uint32_t env_attack_add;
    uint32_t env_decay_sub;
    uint32_t env_sustain_level;
    uint32_t env_release_sub;
    uint32_t env_cur_level;
    uint32_t env_counter;
    uint32_t env_exp_counter;
    uint32_t env_counter_compare;
} rl_sid_voice;

/** @brief The filter and master volume. */
typedef struct rl_sid_filter {
    uint16_t cutoff;
    uint8_t resonance;
    uint8_t voices;
    uint8_t mode;
    uint8_t volume;
    int nyquist_freq;
    int resonance_coeff_div_1024;
    int w0;
    int v_hp;
    int v_bp;
    int v_lp;
} rl_sid_filter;

/** @brief The whole chip; a board saves it by copying. */
typedef struct rl_sid {
    uint64_t cycle;
    int sound_hz;
    uint8_t bus_value;
    uint16_t bus_decay;
    uint8_t pot_x, pot_y;
    rl_sid_voice voice[3];
    rl_sid_filter filter;
    int sample_period;
    int sample_counter;
    float sample_accum;
    float sample_accum_count;
    float sample_mag;
    float ring[RL_SID_RING];
    size_t ring_head, ring_len;
    uint64_t dropped;
} rl_sid;

/**
 * @brief Starts a chip clocked at clock_hz phi2 cycles per second making
 * rate output samples per second, each scaled by magnitude (floooh's
 * magnitude, 0 for silence to 1 for full volume). The output period is
 * clock_hz * 16 / rate in integer arithmetic, as in floooh, so the true rate
 * is the requested one only to that rounding.
 */
void rl_sid_init(rl_sid *s, int clock_hz, int rate, float magnitude);
/** @brief Resets the voices, the filter and the sample accumulator, as floooh's m6581_reset. */
void rl_sid_reset(rl_sid *s);
/** @brief Runs the chip one phi2 cycle at a time until s->cycle is cycle; earlier cycles do nothing. */
void rl_sid_run(rl_sid *s, uint64_t cycle);
/** @brief Writes a register (the address is masked to five bits). */
void rl_sid_write(rl_sid *s, unsigned reg, uint8_t value);
/**
 * @brief Reads a register: POTX, POTY, OSC3 and ENV3 are readable and clear the
 * bus value; every other address returns the last value written to any
 * register while it has not decayed (about 0x2000 cycles), else 0.
 */
uint8_t rl_sid_read(rl_sid *s, unsigned reg);
/** @brief rl_sid_read without its side effect on the bus value. */
uint8_t rl_sid_peek(const rl_sid *s, unsigned reg);
/** @brief Sets the values POTX and POTY read. */
void rl_sid_set_pot(rl_sid *s, uint8_t x, uint8_t y);
/**
 * @brief Moves up to max mono samples completed since the last call into out
 * and returns how many. When the board lets more than RL_SID_RING samples
 * pile up the oldest are dropped and counted in s->dropped.
 */
size_t rl_sid_samples(rl_sid *s, float *out, size_t max);

#endif
