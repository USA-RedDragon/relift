/**
 * @file sound.h
 * @brief The Supervision's sound unit: two square channels (channel 1 on
 * the right DAC, channel 2 on the left), the noise channel and the audio
 * DMA channel, summed per side into a 4-bit DAC that clips at 15, as 16-bit
 * stereo at a host rate.
 *
 * Relift's own code from Kevin Horton's public reverse engineering notes
 * (Supervision_Tech.txt V4.00, 2011) and Osman Celimli's notes
 * (EQU_WATARA.asm, tailchao.com/Wataroo/EQU_WATARA.asm), facts only. Time is
 * in CPU clocks (4 MHz) from power on. A frame tick is every clock that is a
 * multiple of 65536 (the NMI's). A nonzero length X written at a clock
 * loads the counter and turns the channel on; each tick turns it off when
 * the counter is 0 and else counts it down, so it plays X to X+1 frames; a
 * 0 write turns it off at the next tick. The force bit (0x2012 / 0x2016
 * bit 6, 0x202A bit 1) keeps the channel on while the counter runs. The
 * square divider underflows every 2*(D+1) clocks (11-bit D) and the 8-step
 * duty pattern advances every second underflow, so the period is 32*(D+1)
 * clocks; a write of either divider register, or of the config with the
 * force bit while the counter is not counting, reloads the divider and keeps
 * the step. The noise LFSR is 15 bits, shifted up with the XOR of bits 14 and
 * 13 (or 6 and 5) entering bit 0 and sounding as the output; it steps on the
 * clocks that are multiples of its divisor (8 << n, 32768 for 14, 65536 for
 * 15), the state at a clock including the step on it, and any 0x202A write
 * sets it to 0x7FFF. The audio DMA fetches byte i at trigger + (2i+1)*P and
 * plays its high nibble, its low nibble at trigger + (2i+2)*P, and finishes
 * (sets its IRQ flag) at trigger + (2n+1)*P with P = 256 << rate; a 0x201C
 * write without bit 7 halts it without the flag, keeping the address and
 * the segments left for the next start.
 */
#ifndef RELIFT_SV_SOUND_H
#define RELIFT_SV_SOUND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief CPU clocks per second. */
#define SV_CLOCK_HZ 4000000u
/** @brief The default host rate. */
#define SV_AUDIO_RATE 44100u
/** @brief The host sample of DAC level 1 (level 15 is 32760). */
#define SV_SOUND_SCALE 2184
/** @brief Stereo frames made and not yet taken. */
#define SV_SOUND_HELD 4096u
/** @brief Clocks per frame tick: the length counters and the NMI. */
#define SV_PRESCALER 65536u

/** @brief Reads a byte of the CPU bus for the audio DMA: the bank its control register selects shows at 0x8000-0xBFFF. */
typedef uint8_t sv_sound_fetch(void *opaque, uint16_t addr, uint8_t bank);

/** @brief One square channel. */
typedef struct sv_square {
    uint8_t flo, fhi, vol_duty, len;
    /** @brief The divider's last reload clock and the underflows counted before it. */
    uint64_t div_at, steps;
    /** @brief The frame tick that turns the channel off unless forced. */
    uint64_t stop_at;
} sv_square;

/** @brief The sound unit. */
typedef struct sv_sound {
    sv_square sq[2];
    uint8_t noise_fv, noise_len, noise_ctl;
    uint64_t noise_stop_at;
    uint16_t lfsr;
    /** @brief The clock up to which the LFSR has stepped (exclusive). */
    uint64_t lfsr_at;
    uint8_t dma_lo, dma_hi, dma_len, dma_ctl;
    bool dma_on;
    uint64_t dma_start;
    uint16_t dma_addr;
    uint32_t dma_bytes;
    uint32_t dma_period;
    /** @brief The byte fetched last and its index, so a byte is read once. */
    int64_t dma_fetched;
    uint8_t dma_byte;
    /** @brief Set when a DMA sample ends; the machine's IRQ status bit 1. */
    bool dma_irq;
    sv_sound_fetch *fetch;
    void *opaque;
    uint32_t rate;
    uint64_t frames;
    int16_t held[2 * SV_SOUND_HELD];
    size_t at, len;
    uint64_t dropped;
} sv_sound;

/** @brief Starts the unit silent at clock 0; fetch reads the audio DMA's bytes. */
void sv_sound_init(sv_sound *s, uint32_t rate, sv_sound_fetch *fetch, void *opaque);
/** @brief The square channel's period in clocks. */
uint32_t sv_square_period(const sv_square *q);
/** @brief The noise divisor of a CH4_Freq_Vol frequency field (0-15). */
uint32_t sv_noise_divisor(uint8_t f);
/** @brief The LFSR's feedback, its output: bits 14^13 (long) or 6^5. */
uint8_t sv_lfsr_out(uint16_t lfsr, bool long_mode);
/** @brief Shifts the 15-bit LFSR once with the long or short taps and returns it. */
uint16_t sv_lfsr_step(uint16_t lfsr, bool long_mode);
/** @brief The left and right DAC levels (0-15) at clock now; the clock must not go back. */
void sv_sound_level(sv_sound *s, uint64_t now, uint8_t *left, uint8_t *right);
/** @brief Makes the host frames due before clock now. */
void sv_sound_catch_up(sv_sound *s, uint64_t now);
/** @brief Catches up to now, then writes register reg (0x2010-0x202F) with v. */
void sv_sound_write(sv_sound *s, uint64_t now, uint16_t reg, uint8_t v);
/** @brief The clock the audio DMA finishes at, or UINT64_MAX when it is not playing. */
uint64_t sv_sound_dma_end(const sv_sound *s);
/** @brief Updates the DMA state to now: at its end it stops, stores the advanced address and length 0 and sets dma_irq. */
void sv_sound_dma_update(sv_sound *s, uint64_t now);
/** @brief Catches up to now and writes up to max stereo frames (left, right interleaved); returns how many. */
size_t sv_sound_take(sv_sound *s, uint64_t now, int16_t *out, size_t max);

#endif
