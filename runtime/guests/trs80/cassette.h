/**
 * @file cassette.h
 * @brief A TRS-80 CAS tape image played back as the pulses the cassette
 * input sees, after MAME's src/lib/formats/trs_cas.cpp (BSD-3-Clause, facts
 * only): the tape is a run of cycles of 44100 Hz samples (22050 Hz for a
 * Level I 250 baud tape).
 *
 * Level I and II (250 and 500 baud): every bit is a clock cycle and a data
 * cycle; a cycle is 32 silent samples then, for a clock or a 1 bit, 6 high
 * and 6 low; one extra silent cycle follows the first A5 sync byte.
 * Model III/4 1500 baud (a tape starting with 55): a 1 bit is 8 high and 8
 * low samples, a 0 bit 16 and 16; one silent 44-sample cycle follows the
 * first byte that is not 55. Two silent cycles end either tape.
 */
#ifndef RELIFT_TRS80_CASSETTE_H
#define RELIFT_TRS80_CASSETTE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    RL_TRS80_CAS_500 = 0,
    RL_TRS80_CAS_250 = 1,
    RL_TRS80_CAS_1500 = 2,
} rl_trs80_cas_speed;

/** Tape playback: the bytes are not owned and must outlive the tape. The
 * cursor only moves forward; a seek backwards starts over. */
typedef struct {
    const uint8_t *bytes;
    size_t len;
    rl_trs80_cas_speed speed;
    uint32_t rate;
    uint64_t cycle_index;
    uint64_t cycle_start;
    uint64_t cycles;
    bool sync_seen;
    size_t sync_at;
} rl_trs80_tape;

/** Load a CAS image: 1500 baud when it starts with 55, else 500 baud, or
 * 250 when level1 is set. */
void rl_trs80_tape_init(rl_trs80_tape *t, const uint8_t *bytes, size_t len, bool level1);
/** Length of the tape in samples. */
uint64_t rl_trs80_tape_samples(rl_trs80_tape *t);
/** Signal level at sample s: -1 low, 0 silent, 1 high. */
int rl_trs80_tape_level(rl_trs80_tape *t, uint64_t s);
/** The first sample after s whose level differs from the one at s, or
 * UINT64_MAX past the end. */
uint64_t rl_trs80_tape_next_change(rl_trs80_tape *t, uint64_t s);
/** Samples to the first nanosecond of that sample (ceiling), and a
 * nanosecond to its sample (floor). */
uint64_t rl_trs80_tape_ns(const rl_trs80_tape *t, uint64_t samples);
uint64_t rl_trs80_tape_sample_at(const rl_trs80_tape *t, uint64_t ns);

#endif
