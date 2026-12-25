/**
 * @file vsu.h
 * @brief The Virtual Boy's sound unit (VSU): five wave channels that step
 * through 32 six-bit samples of PCM wave memory, channel 5's frequency sweep
 * and modulation, channel 6's 15-bit noise shift register with its tap
 * select, the envelopes, the stereo levels, the auto-off interval and the
 * stop register, mixed as the hardware does into 10-bit stereo at one
 * sample per 480 CPU clocks (41,666.7 Hz; the documents round it to 41.7
 * kHz). The host stream is that output through the console's DC-blocking
 * high-pass (100 ohm, 220 uF) scaled to signed 16 bits, in integer
 * arithmetic so a run's samples are the same on every host.
 *
 * Every timer counts ticks of the 5 MHz base clock (four CPU clocks) from
 * the write that started it, and a write takes effect at its own tick: a
 * wave step is 2048 minus the frequency value ticks (ten times that for the
 * noise, whose base clock is 500 kHz), the interval unit 19,200 ticks (3.84
 * ms), the envelope unit 76,800 (15.36 ms) and the frequency modification
 * unit 4,800 or 38,400 (0.96 ms or 7.68 ms). An output sample is taken every
 * 120 ticks from power on and sees every event of its tick.
 *
 * Writes are byte writes at word-aligned addresses below 0x800 (the caller
 * folds the mirrors); writes at other byte lanes are dropped. Wave memory
 * takes writes only while no channel plays, modulation memory only while
 * channel 5 does not.
 *
 * Sources: Planet Virtual Boy's Sacred Tech Scroll (VSU section), facts
 * only, and where it and Mednafen 1.32.1 disagree, Mednafen's measured output
 * (check/oracle/mednafen/vsu-compare.py; no hardware capture settles these,
 * and no Mednafen code is used here): a repeating envelope wraps (15 to 0
 * growing, 0 to 15 decaying) where the scroll reloads Value; the sweep stops
 * channel 5 when the value it applies at a frame's end is above 2047, so the
 * last valid value plays one more frame, and only while the function is
 * enabled, where the scroll stops it at the frame's start even when disabled;
 * the noise register restarts at 1, not all zeroes; and the noise output is a
 * latch of the register's bit 0 taken every 120 ticks of the channel's play,
 * which keeps its value and its phase while the channel is stopped.
 */
#ifndef RELIFT_VB_VSU_H
#define RELIFT_VB_VSU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief CPU clocks per output sample. */
#define VB_VSU_CLOCKS 480u
/** @brief The output rate the host stream is opened with, rounded from 20 MHz / 480. */
#define VB_VSU_RATE 41667u
/** @brief Base clocks of a wave channel (5 MHz) and of the noise channel (500 kHz) per output sample. */
#define VB_VSU_WAVE_TICKS 120u
#define VB_VSU_NOISE_TICKS 12u
/** @brief Output samples per interval unit, envelope unit and the two frequency modification units. */
#define VB_VSU_INTERVAL_UNIT 160u
#define VB_VSU_ENVELOPE_UNIT 640u
#define VB_VSU_SWEEP_FAST 40u
#define VB_VSU_SWEEP_SLOW 320u
/** @brief CPU clocks per tick of the base clock, and ticks per output sample. */
#define VB_VSU_TICK_CLOCKS 4u
#define VB_VSU_SAMPLE_TICKS 120u
/** @brief Ticks of the interval unit, the envelope unit and the two frequency modification units. */
#define VB_VSU_INTERVAL_TICKS (VB_VSU_INTERVAL_UNIT * VB_VSU_SAMPLE_TICKS)
#define VB_VSU_ENVELOPE_TICKS (VB_VSU_ENVELOPE_UNIT * VB_VSU_SAMPLE_TICKS)
#define VB_VSU_SWEEP_FAST_TICKS (VB_VSU_SWEEP_FAST * VB_VSU_SAMPLE_TICKS)
#define VB_VSU_SWEEP_SLOW_TICKS (VB_VSU_SWEEP_SLOW * VB_VSU_SAMPLE_TICKS)
/** @brief Stereo frames the host buffer holds. */
#define VB_VSU_BUFFER 4096u

/** @brief Register offsets inside a channel's 0x40-byte page from 0x400. */
#define VB_VSU_INT 0x00u
#define VB_VSU_LRV 0x04u
#define VB_VSU_FQL 0x08u
#define VB_VSU_FQH 0x0Cu
#define VB_VSU_EV0 0x10u
#define VB_VSU_EV1 0x14u
#define VB_VSU_RAM 0x18u
#define VB_VSU_SWP 0x1Cu
/** @brief SSTOP's offset. */
#define VB_VSU_SSTOP 0x580u
/** @brief Modulation memory's offset. */
#define VB_VSU_MOD 0x280u

/** @brief One channel. */
typedef struct vb_vsu_chan {
    /** @brief The registers as written: SxINT, SxLRV, SxEV0, SxEV1, SxRAM. */
    uint8_t intv, lrv, ev0, ev1, ram;
    /** @brief Generating sound. */
    bool active;
    /** @brief The frequency value last written and the current one. */
    uint16_t freq, cur;
    /** @brief Ticks to the next sample step, and the position in wave memory. */
    uint32_t delay;
    uint8_t pos;
    /** @brief Ticks left before the auto-off, while SxINT's Auto is set. */
    uint32_t left;
    /** @brief The envelope level and the ticks left of its frame. */
    uint8_t env;
    uint32_t env_left;
    /** @brief The noise shift register (channel 6). */
    uint16_t lfsr;
} vb_vsu_chan;

/** @brief The sound unit. */
typedef struct vb_vsu {
    /** @brief The bytes written below 0x800 (wave and modulation memory, the registers). */
    uint8_t mem[0x800];
    /** @brief The six channels. */
    vb_vsu_chan ch[6];
    /** @brief S5SWP as written. */
    uint8_t swp;
    /** @brief Channel 5's frequency modification: ticks into its frame and the frame's length, the value its frame computed, the modulation position, modulation finished. */
    uint32_t mod_elapsed, mod_len;
    uint8_t mod_pos;
    bool mod_done;
    /** @brief The noise channel's output, 0 or 63, taken from the shift register's bit 0 every 120 ticks the
     * channel plays, and the ticks of play left to the next take. */
    uint8_t noise_latch;
    uint32_t latch_left;
    /** @brief CPU clocks not yet a whole tick, the ticks since power on and the tick of the next output sample. */
    uint32_t acc;
    uint64_t tick, next_sample;
    /** @brief The high-pass's last input and output, per side. */
    int32_t hp_in[2], hp_out[2];
    /** @brief The last 10-bit output per side. */
    uint16_t raw[2];
    /** @brief The host frames not yet taken (interleaved left, right), the channel sums they came from before the
     * mixer kept their top 10 bits, their count and the read index. */
    int16_t buf[2u * VB_VSU_BUFFER];
    uint16_t sums[2u * VB_VSU_BUFFER];
    uint32_t head, count;
    /** @brief Samples made and frames dropped because the buffer was full. */
    uint64_t samples, dropped;
} vb_vsu;

/** @brief Clears u to its power-on state: every channel off, memory zero. */
void vb_vsu_reset(vb_vsu *u);
/** @brief A byte write at off (below 0x800). */
void vb_vsu_write(vb_vsu *u, uint32_t off, uint8_t v);
/** @brief A byte read at off: the byte last written (reads are undefined on the console). */
uint8_t vb_vsu_read(const vb_vsu *u, uint32_t off);
/** @brief Runs u for clocks CPU clocks, making a sample at every VB_VSU_SAMPLE_TICKS ticks. */
void vb_vsu_run(vb_vsu *u, uint64_t clocks);
/** @brief Runs u for one output sample's VB_VSU_CLOCKS; the last sample's 10-bit left and right values are in u->raw. */
void vb_vsu_sample(vb_vsu *u);
/** @brief Takes at most max stereo frames into pcm, and their channel sums into sums when it is not NULL; the count
 * taken. */
size_t vb_vsu_take(vb_vsu *u, int16_t *pcm, uint16_t *sums, size_t max);

#endif
