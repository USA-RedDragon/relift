/**
 * @file cdda.h
 * @brief The Sega CD's CD-DA output, an LC7883 DAC: 44.1 kHz stereo frames
 * from audio sectors, scaled by the fader at the sub CPU's $FF8034, queued
 * for the host to drain.
 *
 * Ported from ares (md/mcd/cdd-dac.cpp, io-internal.cpp). It carries this
 * notice:
 *
 * Copyright (c) 2004-2025 ares team, Near et al
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 *
 * The fader coefficient is $4000 at unity; each output frame moves the
 * applied coefficient one step toward the written one, as in ares. The
 * de-emphasis field is kept but no filter is applied (ares applies a
 * high-shelf filter in its audio stream). Results above unity gain saturate
 * to 16 bits.
 */
#ifndef RELIFT_SEGACD_CDDA_H
#define RELIFT_SEGACD_CDDA_H

#include <stddef.h>
#include <stdint.h>

/** @brief Output rate in frames per second. */
#define SEGACD_CDDA_RATE 44100u
/** @brief Frames the queue holds before new frames are dropped. */
#define SEGACD_CDDA_QUEUE 8192u

/** @brief The DAC and its output queue. */
typedef struct segacd_cdda {
    /** @brief $FF8034 bit 1: double rate. */
    uint8_t rate;
    /** @brief $FF8034 bits 2-3: 0 off, 1 44.1 kHz, 2 32 kHz, 3 48 kHz. */
    uint8_t deemphasis;
    /** @brief History per channel for the first-order 50/15 µs filter. */
    double filter_state[2];
    int16_t filter_input[2];
    /** @brief The written coefficient; bits 6-15 come from $FF8034. */
    uint16_t attenuator;
    /** @brief The coefficient applied to the next frame. */
    uint16_t attenuated;
    /** @brief Queued frames, left then right. */
    int16_t queue[SEGACD_CDDA_QUEUE * 2];
    /** @brief Index of the oldest queued frame. */
    uint32_t head;
    /** @brief Queued frame count. */
    uint32_t count;
    /** @brief Frames dropped because the queue was full. */
    uint64_t dropped;
} segacd_cdda;

/** @brief Powers the DAC on: unity fader, empty queue. */
void segacd_cdda_reset(segacd_cdda *d);
/** @brief Writes $FF8034: rate, de-emphasis and fader. */
void segacd_cdda_write_fader(segacd_cdda *d, uint16_t value);
/** @brief Scales one 16-bit stereo frame by the fader and queues it. */
void segacd_cdda_frame(segacd_cdda *d, int16_t left, int16_t right);
/** @brief Copies up to max queued frames (left, right pairs) to out; returns the count. */
size_t segacd_cdda_drain(segacd_cdda *d, int16_t *out, size_t max);

#endif
