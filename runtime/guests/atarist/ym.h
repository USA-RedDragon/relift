/**
 * @file ym.h
 * @brief The Atari ST's YM2149 at 2 MHz in catch-up timing. The tone, noise,
 * envelope and mixer core is emu2149 (MIT, runtime/third_party/emu2149) with
 * its YM2149 volume table, run at the chip's own rate of one sample per 8
 * chip clocks (250 kHz, 4000 ns); this file adds the register file the ST
 * sees, the two I/O ports and the sample buffer.
 *
 * Time is nanoseconds since reset. Sample k is complete at k * 4000 ns; a
 * register access at time t first makes every sample completed by t. Each
 * sample holds the three channel outputs and their sum before any
 * resampling; the caller drains them.
 *
 * Ports A and B are outputs when register 7 bit 6 or 7 is set and read back
 * their latch; as inputs the pins float high and read 0xFF. The port pins
 * are reported through the port callback whenever they change.
 */
#ifndef RELIFT_ATARIST_YM_H
#define RELIFT_ATARIST_YM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "emu2149.h"
#include "ser.h"

#define RL_YM_CLOCK_HZ 2000000u
#define RL_YM_SAMPLE_NS 4000u
#define RL_YM_BUF 4096u

typedef struct rl_ym_sample {
    uint16_t ch[3];
    uint16_t mix;
} rl_ym_sample;

typedef void (*rl_ym_port_fn)(void *user, uint64_t ns, unsigned port, uint8_t pins);

typedef struct rl_ym {
    PSG psg;
    uint8_t mixer;
    uint8_t port[2];
    uint8_t reg;
    uint8_t pins[2];
    uint64_t samples;
    rl_ym_sample buf[RL_YM_BUF];
    size_t head;
    size_t count;
    uint64_t dropped;
    rl_ym_port_fn port_fn;
    void *user;
} rl_ym;

/** Power on: silent, time 0, empty buffer, both ports inputs; hooks are kept. */
void rl_ym_reset(rl_ym *y);
void rl_ym_set_port_hook(rl_ym *y, rl_ym_port_fn fn, void *user);
/** Makes every sample completed by ns. */
void rl_ym_catch_up(rl_ym *y, uint64_t ns);
/** Selects a register (the low 4 bits; the ST decodes no others). */
void rl_ym_select(rl_ym *y, uint64_t ns, uint8_t value);
/** Writes the selected register. */
void rl_ym_write(rl_ym *y, uint64_t ns, uint8_t value);
/** Reads the selected register. */
uint8_t rl_ym_read(rl_ym *y, uint64_t ns);
/** The pins of port 0 (A) or 1 (B). */
uint8_t rl_ym_pins(const rl_ym *y, unsigned port);
/** The time the next sample completes. */
uint64_t rl_ym_next_sample(const rl_ym *y);
/** Moves up to max samples, oldest first, out of the buffer; returns how many. */
size_t rl_ym_drain(rl_ym *y, rl_ym_sample *out, size_t max);

void rl_ym_save(const rl_ym *y, rl_stw *w);
bool rl_ym_load(rl_ym *y, rl_str *r);

#endif
