/**
 * @file tone.h
 * @brief The Channel F's tone generator: port 5 bits 6-7 pick silence, a
 * 1 kHz, a 500 Hz or a 120 Hz square wave (the byte the CPU writes: 0x40
 * 1 kHz, 0x80 500 Hz, 0xC0 120 Hz), with a decaying level, as 16-bit
 * stereo at a host rate.
 *
 * Relift's own code from the public hardware notes. The square waves run
 * from power on, so the phase is the CPU clock's. A change to a tone sets
 * the level to CHANNELF_TONE_LEVEL; every CHANNELF_TONE_DECAY_CLOCKS CPU
 * clocks it loses 1/128 of itself, as the console's output stage decays.
 * Output frame k is the wave at CPU clock floor(k * clock / rate).
 */
#ifndef RELIFT_CHANNELF_TONE_H
#define RELIFT_CHANNELF_TONE_H

#include <stddef.h>
#include <stdint.h>

/** @brief The default host rate. */
#define CHANNELF_AUDIO_RATE 44100u
/** @brief The level a new tone starts at. */
#define CHANNELF_TONE_LEVEL 0x2000
/** @brief CPU clocks per decay step. */
#define CHANNELF_TONE_DECAY_CLOCKS 1024u
/** @brief Mono samples made and not yet taken. */
#define CHANNELF_TONE_HELD 4096u

/** @brief The generator. */
typedef struct channelf_tone {
    uint32_t rate;
    /** @brief The CPU clock in Hz as numerator / denominator. */
    uint64_t hz_num, hz_den;
    uint8_t tone;
    int32_t level;
    uint64_t next_decay;
    /** @brief Output frames made. */
    uint64_t frames;
    int16_t held[CHANNELF_TONE_HELD];
    size_t at, len;
    /** @brief Samples dropped because nobody took them. */
    uint64_t dropped;
} channelf_tone;

/** @brief Starts the generator for a CPU clock of hz_num / hz_den Hz at rate frames per second; silent. */
void channelf_tone_init(channelf_tone *t, uint64_t hz_num, uint64_t hz_den, uint32_t rate);
/** @brief The frequency of tone (0-3) in Hz, 0 for silence. */
uint32_t channelf_tone_hz(uint8_t tone);
/** @brief Makes the samples due before CPU clock now. */
void channelf_tone_catch_up(channelf_tone *t, uint64_t now);
/** @brief Catches up to now, then takes port 5's byte (the tone in bits 6-7). */
void channelf_tone_write(channelf_tone *t, uint64_t now, uint8_t port5);
/** @brief Catches up to now and writes up to max stereo frames (interleaved left, right) into out; returns how many. */
size_t channelf_tone_take(channelf_tone *t, uint64_t now, int16_t *out, size_t max);

#endif
