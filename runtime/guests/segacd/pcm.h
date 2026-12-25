/**
 * @file pcm.h
 * @brief The Sega CD's RF5C164 PCM chip: eight channels over 64 KiB of wave
 * RAM, and the stereo samples it makes at its own rate.
 *
 * Time is in sub-CPU clocks (12.5 MHz), counted from reset. The chip makes one
 * sample every 384 clocks (32552 Hz); sample k is complete at clock 384k. The
 * caller catches the chip up to the current clock before every register or
 * wave RAM access, so an access is heard by the samples completed after it.
 *
 * Addresses are sub-CPU byte addresses from 0xFF0000 to 0xFF3FFF. The chip
 * sits on the odd bytes; even bytes read 0xFF and ignore writes. Register
 * r (0-8) is at 0xFF0001 + 2r, the channel address counters read at registers
 * 0x10-0x1F, and the wave RAM window of 4 KiB at 0xFF2001 + 2i.
 *
 * Each sample holds the output after the chip's 10-bit DAC step, scaled to
 * -1.0 to 1.0. The caller drains the samples; relift's audio layer resamples.
 */
#ifndef RELIFT_SEGACD_PCM_H
#define RELIFT_SEGACD_PCM_H

#include <stddef.h>
#include <stdint.h>

/** @brief Sub-CPU clocks per sample. */
#define SEGACD_PCM_DIV 384u
/** @brief Samples the buffer holds before it drops the oldest. */
#define SEGACD_PCM_BUF 4096u
/** @brief Bytes of wave RAM. */
#define SEGACD_PCM_RAM 65536u

/** @brief One stereo sample. */
typedef struct segacd_pcm_sample {
    double left;
    double right;
} segacd_pcm_sample;

/** @brief One channel's registers and its 27-bit address counter (16.11 fixed point). */
typedef struct segacd_pcm_channel {
    uint8_t enable;
    uint8_t envelope;
    uint8_t pan;
    uint16_t step;
    uint16_t loop;
    uint8_t start;
    uint32_t address;
} segacd_pcm_channel;

/** @brief Everything a save state holds: registers, wave RAM and the clock. */
typedef struct segacd_pcm_state {
    uint8_t enable;
    uint8_t bank;
    uint8_t channel;
    segacd_pcm_channel ch[8];
    uint8_t ram[SEGACD_PCM_RAM];
    /** @brief Samples made since reset. */
    uint64_t samples;
} segacd_pcm_state;

/** @brief The device: the state and the sample buffer. */
typedef struct segacd_pcm {
    segacd_pcm_state s;
    segacd_pcm_sample buf[SEGACD_PCM_BUF];
    size_t head;
    size_t count;
    /** @brief Samples dropped from a full buffer since reset. */
    uint64_t dropped;
} segacd_pcm;

/** @brief Power on: chip off, all channels off, wave RAM cleared, clock 0. */
void segacd_pcm_reset(segacd_pcm *p);
/** @brief Makes every sample completed by sub-CPU clock until. */
void segacd_pcm_catch_up(segacd_pcm *p, uint64_t until);
/** @brief Reads a byte at sub-CPU address addr (0xFF0000-0xFF3FFF). */
uint8_t segacd_pcm_read(segacd_pcm *p, uint32_t addr);
/** @brief Writes a byte at sub-CPU address addr (0xFF0000-0xFF3FFF). */
void segacd_pcm_write(segacd_pcm *p, uint32_t addr, uint8_t val);
/** @brief Moves up to max samples, oldest first, out of the buffer; returns how many. */
size_t segacd_pcm_drain(segacd_pcm *p, segacd_pcm_sample *out, size_t max);
/** @brief Copies the state out. */
void segacd_pcm_save(const segacd_pcm *p, segacd_pcm_state *out);
/** @brief Loads a saved state and empties the buffer. */
void segacd_pcm_restore(segacd_pcm *p, const segacd_pcm_state *in);

#endif
