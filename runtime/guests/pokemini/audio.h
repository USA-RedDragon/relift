/**
 * @file audio.h
 * @brief The Pokémon Mini's sound: timer 3's pivot comparator drives the
 * speaker, scaled by the volume register, and relift renders that drive as
 * a sample stream at a host rate.
 *
 * The drive is high while timer 3's count is at or below its pivot (the
 * comparator of pm-dev-docs Timers that raises interrupt $0A), so a period
 * of preset + 1 counts is high for pivot + 1 of them: the frequency comes
 * from the preset and the duty from the pivot (pm-dev-docs PM_Audio). In
 * 16-bit mode the whole count is compared with the whole pivot; in 8-bit
 * mode the high half's count with the pivot's high byte, as the Timers page
 * gives for the pivot interrupt. A stopped timer holds its count, and so
 * the drive.
 *
 * Registers: AUD_CTRL ($2070) and AUD_VOL ($2071) keep bits 2-0 and read
 * them back, the other bits read 0. AUD_VOL bits 1-0 select the level of
 * pm-dev-docs PM_Audio: 0 silence, 1 and 2 half, 3 full; bit 2 is the
 * cartridge power latch (1 off), kept for the cartridge device. Either of
 * AUD_CTRL's bits 1-0 set mutes the speaker (pm-dev-docs: "Mutes audio if
 * not 0!?"; PokeMini tests bits 1-0).
 *
 * The output is a unipolar level: PM_AUDIO_HALF or PM_AUDIO_FULL while the
 * drive is high, PM_AUDIO_SILENCE while it is low or muted, on PokeMini's
 * 16-bit sample scale. No published measurement of the speaker or of the
 * analog path behind the volume switch exists, so relift models none: the
 * level is the ideal drive and the host stage may filter it.
 *
 * Rendering: each output sample is the exact mean of the level over its
 * span of oscillator 1 clocks (a box filter integrating every PWM edge to
 * the clock, so no edge is point-sampled), rounded to the nearest integer.
 * Sample k of a stream started at clock s at rate num/den Hz spans clocks
 * s + k x 4000000 x den / num to s + (k + 1) x 4000000 x den / num, kept
 * exactly in units of 1/num clock.
 *
 * Time is in oscillator 1 clocks (rl_ctx.time, 4 MHz) from power on. The
 * device reads timer 3's state from the timer block and holds the level
 * between pm_audio_run calls, which the machine makes at every timer event
 * and after every write that can change the drive or the level.
 *
 * Relift's own code from pm-dev-docs (commit
 * f35f0c6023795ce8b508a452720ebb17e1a57b07) PM_Audio, PM_Registers and
 * Timers; checked against PokeMini by check/oracle/pokemini, whose README
 * lists where PokeMini's output differs (PM_AUDIO_PM_* turn its rules on).
 */
#ifndef RELIFT_POKEMINI_AUDIO_H
#define RELIFT_POKEMINI_AUDIO_H

#include <stddef.h>
#include <stdint.h>

#include "timers.h"

/** @brief The output level while the drive is low, muted or at volume 0. */
#define PM_AUDIO_SILENCE 0x0000u
/** @brief The output level at volume 1 or 2 while the drive is high. */
#define PM_AUDIO_HALF 0x2000u
/** @brief The output level at volume 3 while the drive is high. */
#define PM_AUDIO_FULL 0x4000u
/** @brief Samples the device keeps until pm_audio_take collects them. */
#define PM_AUDIO_RING 8192u

/**
 * @brief For check/oracle/pokemini only, PokeMini's output rules: in 8-bit
 * mode the 16-bit count against the 16-bit pivot.
 */
#define PM_AUDIO_PM_COUNT16 0x01u
/** @brief PokeMini: a 16-bit preset below 128 holds the drive high. */
#define PM_AUDIO_PM_HISS 0x02u
/**
 * @brief PokeMini: pivot x $1FFF / preset ($1FFE above $1FFF, 0 for preset
 * 0) times 0, 1 or 2 (the volume its last unmuted register write chose) is
 * added to the level, muted or not.
 */
#define PM_AUDIO_PM_OFFSET 0x04u
/** @brief Every PokeMini rule. */
#define PM_AUDIO_PM_ALL 0x07u

/** @brief The sound device. */
typedef struct pm_audio {
    /** @brief AUD_CTRL and AUD_VOL, bits 2-0. */
    uint8_t ctrl, vol;
    /** @brief PM_AUDIO_PM_* rules (0 for relift's model). */
    uint8_t rules;
    /** @brief PokeMini's offset multiplier (PM_AUDIO_PM_OFFSET). */
    uint8_t pm_mul;
    /** @brief The timer block whose timer 3 drives the speaker. */
    const pm_timers *timers;
    /** @brief The clock the device has run to and the level from it on. */
    uint64_t now;
    uint32_t level;
    /** @brief The stream's rate num / den Hz (reduced; num 0: no stream). */
    uint64_t rate_num, rate_den;
    /** @brief Units (1/rate_num clock) a sample spans, units run into the current one and level x units summed. */
    uint64_t span, filled, sum;
    /** @brief The finished samples not yet taken: count from head, and those lost to a full ring. */
    int16_t ring[PM_AUDIO_RING];
    uint32_t head, count;
    uint64_t dropped;
    /** @brief Samples finished since the stream started. */
    uint64_t samples;
} pm_audio;

/** @brief Power on: both registers 0, no stream, timer 3 of timers drives it. */
void pm_audio_reset(pm_audio *a, const pm_timers *timers, uint8_t rules);
/** @brief Whether the device answers register reg (the low byte of $20xx). */
int pm_audio_owns(uint8_t reg);
/** @brief Reads AUD_CTRL or AUD_VOL. */
uint8_t pm_audio_read(const pm_audio *a, uint8_t reg);
/** @brief Writes AUD_CTRL or AUD_VOL at clock now (the device runs to now first). */
void pm_audio_write(pm_audio *a, uint64_t now, uint8_t reg, uint8_t value);
/** @brief Integrates the held level to clock until, then takes the level of the timers' state. */
void pm_audio_run(pm_audio *a, uint64_t until);
/** @brief The level the registers and timer 3's state give now (the timers as they are). */
uint32_t pm_audio_level(const pm_audio *a);
/** @brief Whether timer 3's comparator drives the speaker high now. */
int pm_audio_drive(const pm_audio *a);
/**
 * @brief Starts a stream at rate num / den Hz from the device's clock,
 * dropping any samples not taken. num 0 stops it. Returns 0, or -1 when den
 * is 0, or the reduced num does not fit 32 bits, or a sample spans more than
 * 2^40 units.
 */
int pm_audio_start(pm_audio *a, uint64_t num, uint64_t den);
/** @brief Moves up to max finished samples to out, oldest first; returns how many. */
size_t pm_audio_take(pm_audio *a, int16_t *out, size_t max);

#endif
