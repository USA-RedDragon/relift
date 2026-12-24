/**
 * @file ym2610.h
 * @brief The YM2610 (OPNB) sound chip of the Neo Geo: four FM channels, three
 * SSG channels, six ADPCM-A channels and one ADPCM-B channel, with the timers,
 * the status and IRQ, the four-port interface and the two ADPCM ROM regions.
 *
 * Time is in master clocks (8 MHz on the console), counted from reset. The
 * chip makes one sample every 144 clocks; sample k is complete at clock 144k.
 * A write or read at clock t first catches the chip up: every sample complete
 * by t is made and every timer that expires by t fires (a sample is made
 * before a timer that expires on the same clock), so the access is seen by the
 * samples completed after t only. Output is bit-exact to ymfm's YM2610 at its
 * minimum and medium fidelity: one FM clock per sample and the SSG resampled
 * 2:9. Each sample holds the FM plus ADPCM mix of the left and right outputs
 * (clamped to 16 bits) and the SSG mix as ymfm produces them.
 */
#ifndef RELIFT_NEOGEO_YM2610_H
#define RELIFT_NEOGEO_YM2610_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Master clocks per sample. */
#define NEOGEO_YM2610_DIV 144u
/** @brief Samples the buffer holds before it drops the oldest. */
#define NEOGEO_YM2610_BUF 4096u

/** @brief Reads one byte of the ADPCM-A or ADPCM-B sample ROM at a byte address. */
typedef uint8_t (*neogeo_ym2610_rom_fn)(void *user, uint32_t address);
/** @brief Called when the IRQ line changes. */
typedef void (*neogeo_ym2610_irq_fn)(void *user, bool asserted);

/** @brief One sample: FM and ADPCM left and right, and the SSG mix. */
typedef struct neogeo_ym2610_sample {
    int32_t left;
    int32_t right;
    int32_t ssg;
} neogeo_ym2610_sample;

/** @brief One FM operator. */
typedef struct neogeo_ym2610_op {
    uint32_t phase;
    uint16_t env_attenuation;
    uint8_t env_state;
    uint8_t ssg_inverted;
    uint8_t key_state;
    uint8_t keyon_live;
    uint32_t phase_step;
    uint32_t total_level;
    uint32_t block_freq;
    int32_t detune;
    uint32_t multiple;
    uint32_t eg_sustain;
    uint8_t eg_rate[6];
} neogeo_ym2610_op;

/** @brief One FM channel and the operators it owns. */
typedef struct neogeo_ym2610_channel {
    uint32_t choffs;
    int16_t feedback[2];
    int16_t feedback_in;
    uint8_t op[4];
} neogeo_ym2610_channel;

/** @brief The SSG's counters. */
typedef struct neogeo_ym2610_ssg {
    uint8_t regs[16];
    uint32_t tone_count[3];
    uint32_t tone_state[3];
    uint32_t envelope_count;
    uint32_t envelope_state;
    uint32_t noise_count;
    uint32_t noise_state;
    uint32_t sampindex;
    int32_t last[3];
} neogeo_ym2610_ssg;

/** @brief One ADPCM-A channel. */
typedef struct neogeo_ym2610_adpcm_a {
    uint32_t playing;
    uint32_t curnibble;
    uint32_t curbyte;
    uint32_t curaddress;
    int32_t accumulator;
    int32_t step_index;
} neogeo_ym2610_adpcm_a;

/** @brief The ADPCM-B channel. */
typedef struct neogeo_ym2610_adpcm_b {
    uint32_t status;
    uint32_t curnibble;
    uint32_t curbyte;
    uint32_t dummy_read;
    uint32_t position;
    uint32_t curaddress;
    int32_t accumulator;
    int32_t prev_accum;
    int32_t step;
} neogeo_ym2610_adpcm_b;

/** @brief The device: the chip's state, the ROM callbacks and the sample buffer. */
typedef struct neogeo_ym2610 {
    uint8_t regs[0x200];
    uint32_t lfo_counter;
    uint8_t lfo_am;
    neogeo_ym2610_op ops[24];
    neogeo_ym2610_channel ch[6];
    uint32_t env_counter;
    uint8_t status;
    uint8_t irq_mask;
    uint8_t irq_state;
    uint8_t timer_running[2];
    uint8_t total_clocks;
    uint32_t active_channels;
    uint32_t modified_channels;
    uint32_t prepare_count;
    neogeo_ym2610_ssg ssg;
    uint8_t adpcm_a_regs[0x30];
    neogeo_ym2610_adpcm_a adpcm_a[6];
    uint8_t adpcm_b_regs[0x11];
    neogeo_ym2610_adpcm_b adpcm_b;
    uint16_t address;
    uint8_t eos_status;
    uint8_t flag_mask;
    int32_t last_fm[2];
    uint64_t samples;
    uint64_t now;
    int64_t timer_expiry[2];
    uint64_t busy_end;
    void *user;
    neogeo_ym2610_rom_fn read_a;
    neogeo_ym2610_rom_fn read_b;
    neogeo_ym2610_irq_fn irq;
    neogeo_ym2610_sample buf[NEOGEO_YM2610_BUF];
    size_t head;
    size_t count;
    uint64_t dropped;
} neogeo_ym2610;

/** @brief Power on: silent, clock 0, empty buffer; read_a, read_b and irq may be NULL. */
void neogeo_ym2610_reset(neogeo_ym2610 *y, void *user, neogeo_ym2610_rom_fn read_a,
                         neogeo_ym2610_rom_fn read_b, neogeo_ym2610_irq_fn irq);
/** @brief Makes every sample completed by clock until and fires the timers due by then. */
void neogeo_ym2610_catch_up(neogeo_ym2610 *y, uint64_t until);
/** @brief Catches up to clock time, then writes port 0..3 (address, data, address high, data high). */
void neogeo_ym2610_write(neogeo_ym2610 *y, uint64_t time, uint32_t port, uint8_t data);
/** @brief Catches up to clock time, then reads port 0..3 (status, data, status high, data high). */
uint8_t neogeo_ym2610_read(neogeo_ym2610 *y, uint64_t time, uint32_t port);
/** @brief True while the IRQ line is asserted. */
bool neogeo_ym2610_irq_asserted(const neogeo_ym2610 *y);
/** @brief Moves up to max samples, oldest first, out of the buffer; returns how many. */
size_t neogeo_ym2610_drain(neogeo_ym2610 *y, neogeo_ym2610_sample *out, size_t max);
/** @brief Mixes a sample to the console's stereo int16 (FM and ADPCM plus the SSG, clamped). */
void neogeo_ym2610_mix(const neogeo_ym2610_sample *s, int16_t *left, int16_t *right);

#endif
