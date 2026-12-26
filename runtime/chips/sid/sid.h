/**
 * @file sid.h
 * @brief MOS 6581 and CSG 8580 sound interface device (SID), cycle stepped,
 * with the two chip models selectable at run time.
 *
 * The digital side is modelled cycle by cycle from the published die
 * reconstruction facts (see NOTICE): the 24-bit phase accumulators with test,
 * hard sync and ring modulation, the latched pulse comparator, the 23-bit
 * noise LFSR with its two-phase shift one cycle after accumulator bit 19
 * rises, the test-bit shift and the slow test reset, noise write-back from
 * combined waveforms, the floating waveform DAC when no waveform is selected,
 * the envelope generator's 15-bit rate LFSR (and so the ADSR delay bug when a
 * rate is lowered below the running count), the 5-bit exponential divider
 * with its breakpoints at $FF, $5D, $36, $1A, $0E, $06 and $00, the one-cycle
 * R0 and two-cycle count-direction pipeline (and so the wrong rate in the
 * first cycle of attack and decay), the sustain comparator, the counter wrap
 * when the gate toggles before the counter is clocked, the timing of a gate
 * edge that lands on a rate counter match or a divider step, OSC3 and ENV3 readback,
 * the paddle registers and the fading data bus.
 *
 * The analog side differs per model. Combined waveforms come from a per-model
 * line coupling network, fitted to published real-chip OSC3 recordings and
 * solved once into tables, waveform and envelope DACs
 * from per-model R-2R ladders (the 6581's unterminated with leakage, the
 * 8580's terminated), each voice adds its DC level (large on the 6581, which
 * makes $D418 sample playback loud, none on the 8580), the 6581 filter is a
 * state-variable filter with its measured sigmoid cutoff curve, resonance
 * damping law and a level-dependent cutoff (distortion), the 8580 filter a
 * linear one, the 6581 volume DAC is non-binary, and the board output runs
 * through the C64's 16 kHz RC low pass and DC-blocking high pass.
 *
 * Time is the SID's phi2 cycle, a monotonic uint64_t, as in runtime/chips/cia.
 * Every register access must be preceded by rl_sid_run(s, cycle); an access at
 * cycle N happens after N cycles of the chip have completed and before cycle
 * N+1 does. The board picks the output rate at rl_sid_init and drains the mono
 * samples with rl_sid_samples; each sample is the mean of the per-cycle output
 * over its output period.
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

/** @brief The chip model. */
typedef enum rl_sid_model {
    RL_SID_MODEL_6581 = 0,
    RL_SID_MODEL_8580 = 1
} rl_sid_model;

/** @brief Samples the ring holds before the oldest are dropped. */
#define RL_SID_RING 8192u

/** @brief Waveform selections that combine two or more of triangle, sawtooth, pulse and noise. */
#define RL_SID_COMBINED 11

/** @brief The envelope's counting motion. */
typedef enum rl_sid_motion {
    RL_SID_RISING,
    RL_SID_FALLING_TO_SUSTAIN,
    RL_SID_FALLING_TO_ZERO
} rl_sid_motion;

/** @brief One voice: oscillator, noise register, floating waveform lines and envelope generator. */
typedef struct rl_sid_voice {
    uint64_t cycle;
    uint32_t acc;
    uint32_t acc_prev;
    uint16_t freq;
    uint16_t pw;
    uint8_t wave;
    bool sync;
    bool ring;
    bool test;
    bool msb_rising;
    uint16_t last_sample;
    uint16_t pulse_out;
    uint16_t readback;
    uint32_t noise;
    uint16_t noise_visible;
    uint32_t noise_captured;
    uint64_t noise_transfer_at;
    uint64_t noise_normal_transfer_at;
    uint64_t noise_next_leak;
    uint16_t noise_charge[23];
    uint16_t noise_captured_charge[23];
    uint16_t float_value;
    uint16_t float_charge[12];
    uint64_t float_hold_until;
    uint64_t float_next_leak;
    uint8_t env;
    uint8_t env_readback;
    uint8_t attack;
    uint8_t decay;
    uint8_t sustain;
    uint8_t release;
    bool gate_in;
    bool gate_a;
    bool gate_b;
    bool decay_sel;
    rl_sid_motion motion;
    rl_sid_motion requested;
    uint8_t motion_delay;
    uint16_t rate_phase;
    uint16_t rate_target;
    bool rate_matched;
    uint8_t amp_delay;
    bool gate_hold;
    uint8_t curve_delay;
    uint8_t curve_count;
    uint8_t curve_div;
    uint8_t queued_div;
    bool floor_hold;
} rl_sid_voice;

/** @brief The analog state: filter integrators, the board filter and the per-model tables. */
typedef struct rl_sid_analog {
    float wave_dac[4096];
    float env_dac[256];
    float wave_zero;
    float voice_dc;
    float vol_gain[16];
    float cutoff_w[2048];
    float damping[16];
    float mobility[16];
    float level_scale;
    float vbp;
    float vlp;
    float ext_lp;
    float ext_hp;
    float ext_lp_k;
    float ext_hp_k;
    float out_scale;
    uint16_t combined[RL_SID_COMBINED][4096];
} rl_sid_analog;

/** @brief The whole chip; a board saves it by copying. */
typedef struct rl_sid {
    uint64_t cycle;
    int clock_hz;
    int sound_hz;
    rl_sid_model model;
    uint8_t regs[RL_SID_NUM_REGS];
    uint8_t bus_value;
    uint64_t bus_cycle;
    uint8_t pot_x, pot_y;
    rl_sid_voice voice[3];
    uint16_t wave_now[3];
    rl_sid_analog an;
    float last_out;
    uint64_t rate_phase;
    double sample_accum;
    uint32_t sample_accum_count;
    float sample_mag;
    float ring[RL_SID_RING];
    size_t ring_head, ring_len;
    uint64_t dropped;
} rl_sid;

/**
 * @brief Starts a 6581 clocked at clock_hz phi2 cycles per second making rate
 * output samples per second, each scaled by magnitude (0 for silence; at 1 a
 * single full-scale voice at volume 15 reaches about 0.33). Sample k covers
 * the phi2 cycles c with floor(c * rate / clock_hz) == k exactly, with no
 * rounding of the period.
 */
void rl_sid_init(rl_sid *s, int clock_hz, int rate, float magnitude);
/** @brief Selects the chip model, rebuilding its tables; the digital state is kept. */
void rl_sid_set_model(rl_sid *s, rl_sid_model model);
/** @brief Resets the chip as the RES pin does: registers, oscillators, envelopes and filter state cleared. */
void rl_sid_reset(rl_sid *s);
/** @brief Runs the chip one phi2 cycle at a time until s->cycle is cycle; earlier cycles do nothing. */
void rl_sid_run(rl_sid *s, uint64_t cycle);
/** @brief Writes a register (the address is masked to five bits). */
void rl_sid_write(rl_sid *s, unsigned reg, uint8_t value);
/**
 * @brief Reads a register: POTX, POTY, OSC3 and ENV3 are readable and put
 * their value on the data bus; every other address returns the data bus, the
 * last value read or written, each bit of which fades to zero after its own
 * hold time.
 */
uint8_t rl_sid_read(rl_sid *s, unsigned reg);
/** @brief rl_sid_read without its side effect on the data bus. */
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
