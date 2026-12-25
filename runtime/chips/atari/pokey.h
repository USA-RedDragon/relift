/**
 * @file pokey.h
 * @brief POKEY (C012294): four sound channels and timers, the keyboard or
 * keypad scan, eight pot counters, the serial port and the IRQs, for the
 * Atari 400/800, XL, XE, XEGS, the 5200 and 7800 cartridges that carry one.
 *
 * Time ("cycle") counts POKEY input clocks from reset: monotonic, from any
 * source. On the computers and the 5200 that is ANTIC's machine cycle; on a
 * 7800 cartridge it is that cartridge's phi2, which the 7800 stretches.
 * Every access first catches the chip up to the cycle, then acts. No
 * callback may call back into this POKEY.
 *
 * Sound: the chip makes one sample every RL_POKEY_SAMPLE_CYCLES cycles, the
 * mean over those cycles of the four channel outputs (volume-only mode and
 * the 1.79 MHz and joined 16-bit modes included) plus the speaker input, in
 * 1/65535 units, into a ring the machine drains (rl_pokey_drain) and passes
 * through rl_atari_audio (audio.h) to the runtime's audio output.
 *
 * IRQs: timers 1, 2 and 4, the serial port, the keyboard and BREAK set
 * IRQST bits; the irq callback reports every change of the (active low)
 * line at the cycle it happens, and rl_pokey_next_irq gives the next timer
 * IRQ cycle so the machine can bound a run of lifted code.
 * Timings follow the Altirra Hardware Reference Manual (facts only): an
 * 8-bit 1.79 MHz timer has period AUDF + 4, a linked pair N + 7, and a
 * timer restarted by STIMER at cycle t first fires at t + N + 8.
 *
 * Keyboard and keypad: POKEY scans 64 key codes on its K0-K5 lines with
 * the 15 kHz clock while SKCTL enables scanning; the key callback says
 * whether the key at a scan code is down and whether the KR2 line (SHIFT on
 * the computers, the 5200's top buttons) is low. Pots: POTGO starts the
 * counters; each pot's count comes from the pot callback (the machine maps
 * paddles, 5200 analog sticks or a trackball). Serial: a byte written to
 * SEROUT is reported to the serial callback when its last bit has shifted
 * out; rl_pokey_receive delivers a byte from a device (disk drive,
 * cassette) at the cycle its stop bit ends; rl_pokey_set_data_in drives the
 * raw input line for cassette two-tone and bit-level loaders.
 */
#ifndef RELIFT_CHIPS_POKEY_H
#define RELIFT_CHIPS_POKEY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Machine cycles per sound sample (63.9 kHz NTSC). */
#define RL_POKEY_SAMPLE_CYCLES 28u
/** @brief Samples the ring holds before it drops the oldest. */
#define RL_POKEY_AUDIO_BUF 8192u
/** @brief How far ahead rl_pokey_next_irq looks. */
#define RL_POKEY_IRQ_HORIZON 1824u
/** @brief A pot that never reaches its count: nothing is connected (reads 228). */
#define RL_POKEY_POT_OPEN 228u

/** @brief Write registers (address bits 0-3). */
enum rl_pokey_wreg {
    RL_POKEY_AUDF1 = 0x0, RL_POKEY_AUDC1, RL_POKEY_AUDF2, RL_POKEY_AUDC2, RL_POKEY_AUDF3,
    RL_POKEY_AUDC3, RL_POKEY_AUDF4, RL_POKEY_AUDC4, RL_POKEY_AUDCTL, RL_POKEY_STIMER,
    RL_POKEY_SKRES, RL_POKEY_POTGO, RL_POKEY_SEROUT = 0xD, RL_POKEY_IRQEN, RL_POKEY_SKCTL
};
/** @brief Read registers (address bits 0-3). */
enum rl_pokey_rreg {
    RL_POKEY_POT0 = 0x0, RL_POKEY_ALLPOT = 0x8, RL_POKEY_KBCODE, RL_POKEY_RANDOM,
    RL_POKEY_SERIN = 0xD, RL_POKEY_IRQST, RL_POKEY_SKSTAT
};
/** @brief IRQEN and IRQST bits. */
enum rl_pokey_irq_bits {
    RL_POKEY_IRQ_TIMER1 = 1u << 0, RL_POKEY_IRQ_TIMER2 = 1u << 1, RL_POKEY_IRQ_TIMER4 = 1u << 2,
    RL_POKEY_IRQ_SEROC = 1u << 3, RL_POKEY_IRQ_SEROR = 1u << 4, RL_POKEY_IRQ_SERIR = 1u << 5,
    RL_POKEY_IRQ_KEY = 1u << 6, RL_POKEY_IRQ_BREAK = 1u << 7
};

/** @brief What POKEY needs from the machine; any callback may be NULL. */
typedef struct rl_pokey_bus {
    void *user;
    /** @brief The IRQ line changes at cycle; asserted is true while any enabled IRQST bit is pending. */
    void (*irq)(void *user, bool asserted, uint64_t cycle);
    /** @brief Whether the key at scan code (0-63) is down at cycle (the scan step); *kr2 is set when the KR2 line is low. */
    bool (*key)(void *user, uint8_t code, bool *kr2, uint64_t cycle);
    /** @brief The count (0-228) pot index (0-7) reaches, sampled when POTGO starts a scan. */
    uint8_t (*pot)(void *user, unsigned index, uint64_t cycle);
    /** @brief A byte has shifted out of SEROUT; done is the cycle its stop bit ends. */
    void (*serial)(void *user, uint8_t byte, uint64_t done);
} rl_pokey_bus;

/** @brief A timer and sound channel. */
typedef struct rl_pokey_channel {
    uint8_t audf, audc;
    /** @brief The countdown value. */
    uint8_t counter;
    /** @brief Cycles until a pending reload, 0 when none. */
    uint8_t reload_in;
    /** @brief Cycles until a pending fire (IRQ, audio and serial clock), 0 when none. */
    uint8_t fire_in;
    /** @brief The fire is pending (fire_in counts down to it). */
    bool firing;
    /** @brief The output flip-flop. */
    bool output;
} rl_pokey_channel;

/** @brief Everything a save state holds. */
typedef struct rl_pokey_state {
    uint64_t cycle;
    rl_pokey_channel ch[4];
    uint8_t audctl, skctl;
    /** @brief Pending IRQ bits (1 = pending; IRQST reads them inverted), serial output complete excluded. */
    uint8_t pending;
    uint8_t irqen;
    /** @brief SKSTAT error bits 5-7 as read (0 = error), cleared to 1 by SKRES. */
    uint8_t errors;
    /** @brief The high-pass flip-flops of channels 1 and 2. */
    bool highpass[2];
    /** @brief Cycles to the next 64 kHz and 15 kHz clock pulses. */
    uint8_t c64, c15;
    /** @brief The pot counter steps one cycle after the 15 kHz pulse. */
    bool pot_step;
    /** @brief The 4-bit and 5-bit patterns' positions, the 9/17-bit register. */
    uint8_t poly4, poly5;
    uint32_t poly17;
    /** @brief The last four bits of each generator as the channels see them (bit k: k cycles ago). */
    uint8_t hist4, hist5, hist17;
    /** @brief Keyboard scan: counter, compare register, state (0 up, 1 debounce down, 3 down, 2 debounce up). */
    uint8_t kscan, kcompare, kstate;
    bool key_down, shift, control, brk;
    uint8_t kbcode;
    /** @brief Pot scan: counter, targets, live values, scanning bits. */
    uint8_t pot_count;
    uint8_t pot_target[8];
    uint8_t pot[8];
    uint8_t allpot;
    bool pot_scan;
    uint8_t serin;
    /** @brief Serial output: byte waiting in SEROUT, the shifting byte, bits left, clock phase. */
    bool serout_full;
    uint8_t serout;
    uint8_t shift_byte;
    uint8_t shift_bits;
    bool out_phase;
    bool data_in;
    bool speaker;
    bool irq_line;
    uint32_t audio_sum;
    uint8_t audio_clocks;
    uint64_t samples;
} rl_pokey_state;

/** @brief The device: state and sound ring. */
typedef struct rl_pokey {
    rl_pokey_state s;
    rl_pokey_bus bus;
    uint16_t audio[RL_POKEY_AUDIO_BUF];
    size_t head;
    size_t count;
    uint64_t dropped;
} rl_pokey;

/** @brief Power on with the bus. */
void rl_pokey_reset(rl_pokey *p, const rl_pokey_bus *bus);
/** @brief Runs the chip up to cycle until. */
void rl_pokey_catch_up(rl_pokey *p, uint64_t until);
/** @brief Catches up to cycle, then writes register addr (bits 0-3). */
void rl_pokey_write(rl_pokey *p, uint64_t cycle, uint8_t addr, uint8_t data);
/** @brief Catches up to cycle, then reads register addr (bits 0-3). */
uint8_t rl_pokey_read(rl_pokey *p, uint64_t cycle, uint8_t addr);
/**
 * @brief A cycle after cycle up to which the IRQ line stays down with the
 * present registers: the cycle a timer, serial output or BREAK IRQ is first
 * readable, or, when none comes within RL_POKEY_IRQ_HORIZON cycles, that
 * horizon, where the machine asks again. UINT64_MAX when IRQEN is 0. Key,
 * pot and serial input IRQs come from inputs the machine delivers itself.
 * Ask again after every rl_pokey_write.
 */
uint64_t rl_pokey_next_irq(rl_pokey *p, uint64_t cycle);
/** @brief Catches up to cycle, then presses BREAK (IRQST bit 7). */
void rl_pokey_break_key(rl_pokey *p, uint64_t cycle);
/** @brief Catches up to cycle, then puts byte in SERIN and raises the serial input IRQ (overrun when unread). */
void rl_pokey_receive(rl_pokey *p, uint64_t cycle, uint8_t byte);
/** @brief Catches up to cycle, then sets the serial data input line (SKSTAT bit 4). */
void rl_pokey_set_data_in(rl_pokey *p, uint64_t cycle, bool level);
/** @brief Catches up to cycle, then sets the speaker input mixed into the sound (GTIA CONSOL bit 3). */
void rl_pokey_set_speaker(rl_pokey *p, uint64_t cycle, bool level);
/** @brief The cycle at which sound sample n completes. */
uint64_t rl_pokey_sample_end(uint64_t n);
/** @brief Moves up to max sound samples, oldest first, out of the ring; returns how many. */
size_t rl_pokey_drain(rl_pokey *p, uint16_t *out, size_t max);

#endif
