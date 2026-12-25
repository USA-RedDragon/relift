/**
 * @file beeper.h
 * @brief The 1-bit speaker of the PC-98: the output of PIT channel 1 gated by
 * the buzzer-stop bit of system PPI port C (bit 3, 1 = stopped).
 *
 * The beeper keeps a short log of snapshots of PIT channel 1, one taken
 * whenever the machine reprograms the timer or writes port C, and renders
 * samples by evaluating the snapshot in force at each sample's time with
 * the timer's closed-form output. Point sampling at integer nanosecond
 * times: the same inputs always give the same samples. Stopped is 0; a
 * running speaker is +RL_PC98_BEEPER_AMP while the output is high and
 * -RL_PC98_BEEPER_AMP while low.
 */
#ifndef RELIFT_PC98_BEEPER_H
#define RELIFT_PC98_BEEPER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pit.h"

/** @brief Half the peak-to-peak amplitude of a running speaker. */
#define RL_PC98_BEEPER_AMP 6000
/** @brief Snapshots kept. */
#define RL_PC98_BEEPER_LOG 64u

/** @brief One snapshot: from ns on, channel 1 is ch and the speaker is enabled or stopped. */
typedef struct rl_pc98_beeper_seg {
    uint64_t ns;
    rl_pc98_pit_ch ch;
    bool enabled;
} rl_pc98_beeper_seg;

/** @brief The speaker; everything a save state holds. */
typedef struct rl_pc98_beeper {
    rl_pc98_beeper_seg log[RL_PC98_BEEPER_LOG];
    unsigned count;
    uint32_t hz;
} rl_pc98_beeper;

/** @brief Powers on stopped, for a timer clock of hz. */
void rl_pc98_beeper_reset(rl_pc98_beeper *b, uint32_t hz);
/** @brief Records the timer's channel 1 and whether the buzzer runs from ns on. */
void rl_pc98_beeper_update(rl_pc98_beeper *b, const rl_pc98_pit *pit, bool enabled, uint64_t ns);
/**
 * @brief Renders n samples at rate Hz, sample i taken at start_ns + i * 10^9 / rate.
 * Times before the first snapshot are stopped.
 */
void rl_pc98_beeper_render(const rl_pc98_beeper *b, int16_t *out, size_t n, uint32_t rate, uint64_t start_ns);
/** @brief Drops the snapshots that are no longer needed to render from ns on. */
void rl_pc98_beeper_discard(rl_pc98_beeper *b, uint64_t ns);

#endif
